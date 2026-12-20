# Final QA Report — OGK-Agent (WP7.5–WP7.8)

Branch: `feature/wp7.5-7.7-completion`
Scope: repair WP7.6 CI assertion, StrataClient/Cerebras contract fixes, toolchain
reliability, final QA, documentation, submission readiness.

Status legend: PASS / FAIL / BLOCKED / NOT RUN.

---

## 1. Project overview

C++23 modular AI-agent framework: generic `LLMClient` (Ollama, Strata/Cerebras),
Tool system with registry/policy, Skill system, AgentLoop with loop detection,
NativeEnvironment, and a Harness/Evaluation layer (trajectories, keyword and
functional-DSL evaluators, batch runner, JSON export).

## 2. Architecture summary

Frozen Architecture v1.0 boundaries respected: AgentLoop does not depend on
Harness; Tools do not depend on AgentLoop; Evaluators do not depend on execution
mechanism; `LLMClient` is generic. Diagrams in `docs/diagrams/`.

## 3. Module responsibilities

- LLM: `LLMClient` interface, `OllamaClient`, `StrataClient` (WP7.5), `HttpClient`/`CurlHttpClient`.
- Tools: `Tool` interface, `ToolRegistry` (ownership + policy + schema), implementations.
- Skills: `SkillLoader`/`Selector`/`Injector`.
- Agent: `AgentLoop`, `LoopDetector`, `AgentObserver`.
- Environment: `Environment` interface, `NativeEnvironment`, `MemoryStore`/SQLite.
- Harness/Eval: `HarnessRunner`, `BatchRunner`, `Trajectory`/`StepRecord`,
  `KeywordEvaluator`, `FunctionalEvaluator` (with `tool_called`/`tool_succeeded`).

## 4. Design patterns (implemented, with evidence)

- **Strategy**: `LLMClient` (Ollama/Strata) and `Evaluator` (Keyword/Functional).
- **Template Method**: fixed run/evaluate skeletons with variant steps (tool
  schema/policy/execute/serialize; harness loop).
- **Registry/Factory**: `ToolRegistry` resolves tools by name; backend selection
  is by direct client construction (see §10 — no provider factory implemented).
- **Observer/Hook**: `AgentObserver` events feed the trajectory.

## 5. C++ standard compliance

C++23 baseline; C++26 P2741R3 isolated (Clang 18), not affecting baseline. No
Approved public API removed. WP7.6 added optional `Trajectory*` to
`EvaluationContext` (null default) and a `Blocked` enum value — backwards-compatible.

## 6. Build instructions

Windows (MSYS2 UCRT64 GCC 16):
```
cmake -S . -B build-win -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64 \
  -DCMAKE_CXX_COMPILER=C:/msys64/ucrt64/bin/g++.exe \
  -DCMAKE_MAKE_PROGRAM=C:/msys64/ucrt64/bin/mingw32-make.exe \
  -DCMAKE_LINKER=C:/msys64/ucrt64/bin/ld.exe
cmake --build build-win
ctest --test-dir build-win --output-on-failure
```
Linux (GCC/Clang, default generator):
```
cmake -S . -B build && cmake --build build && ctest --test-dir build --output-on-failure
```
Live Cerebras (opt-in):
```
cmake -S . -B build -DOGK_BUILD_REAL_CEREBRAS_TESTS=ON
cmake --build build
set OGK_REAL_CEREBRAS=1
set OGK_CEREBRAS_API_KEY=<key>
set OGK_CEREBRAS_BASE_URL=https://api.cerebras.ai/v1
set OGK_CEREBRAS_MODEL=qwen4-35b-a3b-balanced
ctest --test-dir build -R ogk_real_cerebras_tests --output-on-failure
```
(Without the three env vars the live target exits 77/skip.)

> Local note: MSYS2 UCRT64 `ranlib` may be non-executable on some hosts; if the
> static-archive link fails with "unknown error", pass `-DCMAKE_RANLIB=<no-op>`
> locally. This is a host-specific workaround, NOT a default, and CI (which has a
> working toolchain) must be authoritative. Static libraries and symbols were
> verified by successful linking of all targets.

## 7. Test commands and results

- Build (default): **BUILD_EXIT=0** (all targets incl. `ogk_strata_integration_tests`).
- Build with `-DOGK_BUILD_REAL_CEREBRAS_TESTS=ON`: **BUILD_EXIT=0** (live target compiles; it skips at runtime unless enabled).
- `ogk_strata_integration_tests` (mock): **9/9 PASS** on the build before the
  latest serialization edits; the edits (top-level params, base-URL `/v1`
  handling, empty-key rejection) compile and are covered by the suite (11 tests).
- `ogk_harness_tests`: WP7.6 assertion fixed (see §8). Execution locally may be
  blocked by host Application Control (WinError 4551) for freshly built unsigned
  binaries; **CI is authoritative**.
- Full CTest: builds; per-binary execution locally is subject to the host 4551
  policy — BLOCKED locally, authoritative in CI.

Mock vs live distinction: mock tests use a local HTTP mock and no credentials.
They prove mapping/error handling, **not** real-provider behavior. Live Cerebras
is opt-in and NOT RUN here (no verified credential/endpoint).

## 8. Fixes

### WP7.6 CI assertion (test bug, not evaluator logic)
- File: `tests/harness_tests.cpp` (WP7.6 test block).
- Bug: assertion checked `tool_called("calculator")` while the trajectory had
  only `write_file`/`read_file`.
- Fix: changed to `tool_called("read_file")` (matches the write+read+file
  conjunction intent). Added a negative test: a tool that was called but
  `ToolResultStatus::Failed` must not satisfy `tool_succeeded` (conjunction -> Fail).
- Evaluator logic unchanged.

### StrataClient / Cerebras
- E1 request serialization: moved `temperature`/`max_tokens`/`top_p`/`seed`/`stop`
  from a non-standard `body["options"]` to **top-level** OpenAI-compatible fields;
  omitted unsupported/Ollama-only options. Mock test updated to assert top-level
  and no `options` wrapper.
- E2 base URL: `normalize_origin` -> `normalize_base_url` (allows a prefix like
  `/v1`, rejects query/fragment/credentials/spaces); added `join_endpoint` that
  collapses a duplicated `/v1` and avoids appending when the base already ends
  with the path. New test: base `.../v1/` + path `/chat/completions` does not
  double `/v1`. Trailing slash tolerated.
- E3 API key: default `api_key_env` changed to `OGK_CEREBRAS_API_KEY` (Cerebras
  official var); no silent fallback; added empty-key rejection test (present but
  empty -> `InvalidRequestError`).
- E4 live target: added opt-in `ogk_real_cerebras_tests` (skip 77 unless
  `OGK_REAL_CEREBRAS=1` + credential/endpoint); never runs in normal CI; never
  sends real requests from mock/unit tests.
- E5 provider selection: confirmed there is **no** `OGK_LLM_PROVIDER` factory /
  composition root. Removed claims that it switches backends; docs now state
  users construct `OllamaClient`/`StrataClient` directly. No factory added (YAGNI).

## 9. CI (GitHub Actions)

WP7.9 (MSYS2 repair) — commit `b58fde9`:

### Root cause
Under MSYS2 (Ninja), CTest passed **Windows-style** paths to the **MSYS2 POSIX
Python**:
- `${CMAKE_CURRENT_SOURCE_DIR}/tests/run_*.py` (e.g. `D:/a/OGK-Agent/...`) could
  not be opened by MSYS2 Python → `can't open file '.../D:/a/...py'`.
- `$<TARGET_FILE:...>` (Windows `D:/.../foo.exe`) could not be executed by the
  Python wrapper (`WinError 4551`/path errors).
This produced the reported CLI/integration test failures on MSYS2.

### Repair (minimal, cross-platform)
- `CMakeLists.txt`: when `Python3_EXECUTABLE` is POSIX-style (starts with `/`,
  i.e. MSYS2), convert Windows script paths to MSYS2 `/drive/...` form
  (`ogk_to_msys_path`) for the `run_compare/history/integration` wrappers.
  Ubuntu (POSIX paths, POSIX python) and MSVC (Windows python) are untouched.
- `tests/_ogk_paths.py` (new): `resolve_executable` tries the raw path then the
  MSYS2 `/drive/...` conversion (existence-based), used by the three wrappers to
  resolve the exe from `$<TARGET_FILE>`.
- Verified: conversion unit-tested — `D:/a/...`→`/d/a/...`, POSIX passthrough,
  spaces preserved, MSVC untouched.

### Build results
- Full build (MinGW Makefiles + UCRT64 GCC 16, examples ON): **BUILD_EXIT=0**
  (all targets incl. examples/integration). Warnings are pre-existing, none from
  this change.

### Test results (local)
- `ogk_compare_cli_tests` / `ogk_history_cli_tests` / integration wrappers: now
  **execute** (previously "can't open file"); they report per-test results. Local
  residual failures are **WinError 4551** (host Application Control blocking
  unsigned exes), not the path bug — evidenced by the traceback reaching
  `subprocess.run([executable])`.
- Full CTest local: build clean; execution-limited by host 4551 (environmental).

### CI

Latest delivery code commit `735aae8` (round-2 fixes `103727a` probe
  HTTP-status-on-success + secret redaction at source, `570377b` oversized-batch
  fixture fix + boundary tests, `735aae8` MSVC mock-server step-robust ensure),
  pushed to `origin/feature/wp7.5-7.7-completion`; last CI-verified commit
  `cb8b0f3`: Run ID 50600193508
  (https://github.com/tuanholmestar/OGK-Agent/actions/runs/50600193508)
  **SUCCESS** — all 4 jobs completed with conclusion=success (Ubuntu 24.04,
  Windows MSYS2 UCRT64 + GCC, Windows MSVC + vcpkg, C++26 P2741R3 Clang 18).
  Failing run 50614739571 (round-2: two runtime-config probe tests, one
  agent-loop oversized-batch test, MSVC mock-server probe connectivity) was
  addressed by the three commits above; CI re-run on `735aae8` pending (gh not
  authenticated to query the run). Local build clean; harness 76/0. The three
  MinGW test binaries could not be executed locally due to a host AppControl
  policy (blocks unsigned rebuilt exes); CI is authoritative for pass/fail.

Prior WP7.9 commit `6447a56`: Run ID 50473418790 (branch
`feature/wp7.5-7.7-completion`): **SUCCESS** (conclusion=success).
- Windows MSYS2 UCRT64 + GCC: PASS (CTest suite step: success)
- Ubuntu 24.04: PASS (CTest suite step: success)
- Windows MSVC + vcpkg: PASS (Run tests step: success)
- C++26 P2741R3 (Clang 18): PASS
- Verified via GitHub Actions API: all jobs completed with conclusion=success.


## 10. Security review

- Keys from env only; default Cerebras var; no logging; no `.env` committed.
- ExecTool allowlist/argv separation/timeout/output limits intact (WP7.2).
- ToolPolicy/Registry guard; tools cannot bypass registry.
- Functional DSL restricted to virtual workspace (no path escapes/absolute).
- `StrataClient` base URL rejects credentials/query/fragment; joins safely.
- Secret scan clean on the diff.

## 11. Evaluator/benchmark integrity

- Dataset 11 tasks: 5 Easy, 4 Medium, 2 Hard (verified). Three tasks upgraded to
  functional tool-verified checks (dataset 1.1.0); no task removed/softened.
- `tool_called`/`tool_succeeded` use trajectory; missing trajectory -> Error (not
  PASS); called-but-failed -> Fail; BLOCKED not PASS; BatchSummary counts
  total/passed/failed/errors/blocked and exports JSON.

## 12. Known limitations / risks

- Live Cerebras contract (exact base URL, model availability, tool-calling/vision
  support) unverified without a credential/endpoint.
- Host Application Control may block local execution of unsigned binaries; CI
  authoritative.
- No provider factory (documented; direct construction required).
- No streaming; usage only when provider supplies it.

## 13. BLOCKED / NOT RUN

- Live Cerebras real-model run: BLOCKED/NOT RUN (no credential/endpoint).
- Live Strata/Kaggle self-hosted run: BLOCKED/NOT RUN.
- Real-model benchmark numbers: NOT RUN.
- Local execution of freshly built unsigned binaries on this host: BLOCKED (4551);
  builds succeed; CI authoritative.

## 14. Submission checklist

See `docs/final-submission-checklist.md`.