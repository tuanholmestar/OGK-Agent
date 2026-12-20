# Benchmark Report — OGK-Agent 11-Task Real Model Benchmark

Branch: `feature/wp7.5-7.7-completion`
HEAD: `6ff3981`
Dataset: `benchmarks/ogk-core/dataset.json` (v1.1.0, 11 tasks)
Status: **BLOCKED** — real-model benchmark not executed

---

## 1. Environment

| Field | Value |
|---|---|
| Provider | Not configured (no live backend connected) |
| Model name | N/A |
| Backend endpoint | N/A |
| Run date | N/A |
| Temperature | 0.0 (per `examples/benchmark.cpp` default) |
| Seed | 42 |
| Max steps | Per-task (from dataset) |
| Program version | HEAD `6ff3981` |
| Dataset version | 1.1.0 |
| Dataset task count | 11 |

---

## 2. Real LLM Connection Status (WP8.2)

**Status: BLOCKED / NOT VERIFIED LIVE**

No real LLM backend was connected during this session. The following were checked:

- **Ollama**: Not installed/running locally. Port 11434 not listening. No `OGK_OLLAMA_BASE_URL` or `OGK_MODEL` env vars set.
- **Strata/Cerebras**: API endpoint `api.cerebras.ai:443` is reachable, but `OGK_CEREBRAS_API_KEY` environment variable is not set. `StrataClient` requires this key and will throw `InvalidRequestError` if missing.

Per the project rules, mock results must not be presented as live benchmark results. No mock benchmark was substituted for the live benchmark.

### User actions required to unblock

**Option A — Ollama (local):**

1. Install Ollama from https://ollama.com
2. Pull a model: `ollama pull <model-name>` (e.g. `llama3.1`, `qwen3`)
3. Start the server: `ollama serve` (default `http://localhost:11434`)
4. Run the benchmark:
   ```
   cmake -S . -B build -DOGK_BUILD_EXAMPLES=ON
   cmake --build build --target ogk_benchmark
   set OGK_OLLAMA_BASE_URL=http://localhost:11434
   set OGK_MODEL=<model-name>
   .\build\ogk_benchmark.exe benchmarks/ogk-core/dataset.json benchmark/runs/<run_id> <model-name>
   ```

**Option B — Strata/Cerebras (Kaggle):**

1. Obtain a Cerebras API key from your Kaggle/Strata workspace.
2. Set environment variables (do NOT hardcode or commit):
   ```
   set OGK_CEREBRAS_API_KEY=<your-key>
   set OGK_CEREBRAS_BASE_URL=https://api.cerebras.ai/v1
   set OGK_CEREBRAS_MODEL=<model-name>
   set OGK_REAL_CEREBRAS=1
   ```
3. Build and run the opt-in live test:
   ```
   cmake -S . -B build -DOGK_BUILD_REAL_CEREBRAS_TESTS=ON
   cmake --build build --target ogk_real_cerebras_tests
   ctest --test-dir build -R ogk_real_cerebras_tests --output-on-failure
   ```
4. Then run the full benchmark using `StrataClient` instead of `OllamaClient` (modify `examples/benchmark.cpp` or construct `StrataClient` directly).

---

## 3. Benchmark Protocol (when unblocked)

When a real backend is available, the benchmark will:

1. Load all 11 tasks from `benchmarks/ogk-core/dataset.json` via `TaskLoader::load_from_file`.
2. Construct the LLM client (`OllamaClient` or `StrataClient`) connected to the real backend.
3. Create a `HarnessRunner` wrapping the client, with `HarnessConfig`:
   - `model`: configured model name
   - `workspace_root`: `<output_root>/workspaces`
   - `skills_directory`: `skills`
   - `agent_config.chat_options.temperature`: 0.0
   - `agent_config.chat_options.seed`: 42
   - Tool allowlist: `calculator`, `write_file`, `read_file`, `memory_save`, `memory_search`
4. Run `BatchRunner::run()` over all 11 tasks, producing:
   - `trajectory_<task_id>.json` per task
   - `batch_summary.json`
   - `run_manifest.json`
5. Each trajectory follows the existing `Trajectory::to_json()` schema (no new schema).
6. No API key, credential, or hidden chain-of-thought is stored in trajectory JSON.

---

## 4. Results (when unblocked)

| Task ID | Difficulty | Status | Steps | Tokens | Time (ms) |
|---|---|---|---:|---:|---:|
| calc-plain | Easy | — | — | — | — |
| status-reply | Easy | — | — | — | — |
| write-exact | Easy | — | — | — | — |
| write-read-back | Easy | — | — | — | — |
| memory-recall | Easy | — | — | — | — |
| calc-to-file | Medium | — | — | — | — |
| transform-copy | Medium | — | — | — | — |
| memory-two-facts | Medium | — | — | — | — |
| conditional-fix | Medium | — | — | — | — |
| report-builder | Hard | — | — | — | — |
| journal-synthesis | Hard | — | — | — | — |

**Success rate: N/A** (no live benchmark executed)

- PASS: 0
- FAIL: 0
- ERROR: 0
- BLOCKED: 11 (all tasks blocked due to no live backend)

Per the project rules, `ERROR` and `BLOCKED` are not included in the success rate denominator. Since no task has a valid PASS/FAIL result, success rate is `N/A`.

---

## 5. Output Structure (when unblocked)

```
benchmark/runs/<run_id>/
    trajectory_calc-plain.json
    trajectory_status-reply.json
    trajectory_write-exact.json
    trajectory_write-read-back.json
    trajectory_memory-recall.json
    trajectory_calc-to-file.json
    trajectory_transform-copy.json
    trajectory_memory-two-facts.json
    trajectory_conditional-fix.json
    trajectory_report-builder.json
    trajectory_journal-synthesis.json
    batch_summary.json
    run_manifest.json
```

Trajectory files use the existing `Trajectory::to_json()` schema: `schema_version`, `task_id`, `model`, `success`, `termination_reason`, `total_tokens`, `total_time_ms`, `error`, `steps[]` (with `step_id`, `assistant_text`, `actions[]`, `tool_results[]`, `input_tokens`, `output_tokens`, `llm_latency_ms`), `evaluation`.

---

## 6. Regression Testing

- C++23 build: library compiles (verified with MinGW64 GCC 12.1; CI-verified with GCC 16/MSVC/GCC 13)
- Example executables (`ogk_benchmark`, `ogk_phase5_benchmark`): link fails on MinGW64 GCC 12.1 due to pre-existing `std::codecvt`/`<filesystem>` issue (not related to WP8 changes; CI toolchains do not have this issue)
- Unit tests: source compiles; test binaries blocked locally by Windows Application Control (WinError 4551); CI authoritative
- CTest: green in CI Run ID 50473418790 (all 4 jobs, CTest suite step PASS on MSYS2 and Ubuntu)
- JSON trajectory parsing: uses existing `nlohmann::json` schema; no new schema introduced
- Secret scan: no API keys, tokens, or credentials in changed files

---

## 7. Remaining Issues

1. **No real LLM backend available** — Ollama not installed/running; Cerebras API key not configured.
2. **Local test execution blocked** — Windows Application Control (WinError 4551) blocks execution of freshly built unsigned binaries; CI is authoritative.
3. **Benchmark not run** — cannot proceed without WP8.2 resolution.

---

## 8. User Actions Required

1. Choose Option A (Ollama) or Option B (Cerebras) from §2.
2. Configure the required environment variables (never share API keys in chat).
3. Build with `-DOGK_BUILD_EXAMPLES=ON` and run `ogk_benchmark`.
4. Save trajectory JSON files and `batch_summary.json` under `benchmark/runs/<run_id>/`.
5. Update this report with actual results (PASS/FAIL/ERROR/BLOCKED per task).
6. Recalculate success rate as `PASS / (PASS + FAIL) * 100%`.
7. Update `docs/final-submission-checklist.md` and `docs/final-qa-report.md` to mark live backend and live benchmark as complete.
