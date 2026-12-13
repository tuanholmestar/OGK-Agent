# Phase 6 Design Specification: Benchmark Dataset & Run Management

## Overview

Phase 6 introduces benchmark dataset management, run provenance tracking, output isolation, and a benchmark example for the OGK Agent Framework. This document specifies the design decisions, schemas, and usage patterns.

**Scope:** WP6.2 (current) through WP6.5 (future)

---

## 1. Unified Workspace ID Validation

### 1.1 Validation Rules

A workspace ID (used for both `task_id` and `run_id`) is valid iff:

1. **Non-empty** — length > 0
2. **Length ≤ 255** characters
3. **Character set** — every character ∈ `[A-Za-z0-9._-]`
4. **Not dot-only** — not composed entirely of `.` characters (e.g., `.`, `..`, `...`)
5. **No trailing dot** — last character ≠ `.`
6. **Stem not reserved** — the substring before the first `.` (or the whole ID if no dot) is not a Windows reserved device name (case-insensitive):
   - `CON`, `PRN`, `AUX`, `NUL`
   - `COM1`–`COM9`
   - `LPT1`–`LPT9`

### 1.2 API

```cpp
namespace ogk::harness {
    [[nodiscard]] bool is_valid_workspace_id(std::string_view id);
}
```

Defined in `task_definition.hpp`, implemented in `task_definition.cpp`.

### 1.3 Application Points

- `TaskLoader::load_from_json()` — validates `task.id`
- `HarnessRunner` constructor — validates `HarnessConfig::run_id`
- `HarnessRunner::set_run_id()` — validates explicit run ID
- `HarnessRunner::run_task()` — validates `task.id` before workspace creation
- `Trajectory::save_to_file()` — validates `task_id` before filename construction

### 1.4 Error Semantics

- `TaskLoader` → throws `TaskLoadError(Kind::ValidationError, ...)`
- `HarnessRunner` / `Trajectory` → throws `std::invalid_argument` with descriptive message

---

## 2. Benchmark Dataset Format

### 2.1 File Location

```
benchmarks/
  README.md
  ogk-core/
    dataset.json
```

### 2.2 Schema (JSON)

```json
{
  "dataset": {
    "dataset_id": "ogk-core",
    "name": "OGK Core Benchmark",
    "version": "1.0.0",
    "description": "Smoke and capability benchmark for the OGK harness.",
    "task_count": 11,
    "difficulties": {
      "calc-plain": "easy",
      "status-reply": "easy",
      "write-exact": "easy",
      "write-read-back": "easy",
      "memory-recall": "easy",
      "calc-to-file": "medium",
      "transform-copy": "medium",
      "memory-two-facts": "medium",
      "conditional-fix": "medium",
      "report-builder": "hard",
      "journal-synthesis": "hard"
    }
  },
  "tasks": [ /* TaskDefinition array */ ]
}
```

### 2.3 Loading

`TaskLoader::load_from_json()` accepts:
- A bare JSON array of tasks
- An object with a `tasks` key containing an array
- A single task object

Metadata under `dataset` is ignored by `TaskLoader` but available for tooling.

### 2.4 Difficulty Labels

Exactly three labels are used:
- `easy`
- `medium`
- `hard`

No other labels are permitted.

### 2.5 ogk-core Dataset (11 Tasks)

| ID | Difficulty | Tools Used | Evaluation |
|----|------------|------------|------------|
| calc-plain | easy | calculator | keyword |
| status-reply | easy | (none required) | response_contains |
| write-exact | easy | write_file | file_equals |
| write-read-back | easy | write_file | keyword |
| memory-recall | easy | memory_save, memory_search | keyword |
| calc-to-file | medium | calculator, write_file | file_equals |
| transform-copy | medium | read_file, write_file | file_equals |
| memory-two-facts | medium | memory_save, memory_search | file_contains |
| conditional-fix | medium | read_file, write_file | file_equals |
| report-builder | hard | calculator, write_file | file_contains |
| journal-synthesis | hard | memory_search, write_file | file_contains |

**Distribution:** 5 easy, 4 medium, 2 hard.

---

## 3. Output Isolation

### 3.1 Directory Convention

```
<workspace_root>/<run_id>/<task_id>/
<output_root>/<run_id>/
  run_manifest.json
  batch_summary.json
  trajectory_<task_id>.json
```

### 3.2 Guard Rules

1. **Output directory must not exist yet** — `BatchRunner::run()` rejects an output directory that already exists, even if it is empty
2. **No overwrites** — existing artifacts are never deleted or overwritten
3. **Race-safe** — uses `std::filesystem::create_directory()` on the final output directory after creating parents, so concurrent runs targeting the same directory cannot both proceed
4. **Caller picks a fresh path** — because any existing directory blocks the run, the caller must choose a new, unused output directory per run

### 3.3 Error Behavior

Throws `std::runtime_error` with message:
> "Output directory '...' already exists. Choose a new output directory to avoid overwriting previous run artifacts."

### 3.4 Caller Responsibility

The caller (benchmark example, CI script, user) must generate a unique output directory per run, typically using the run ID.

---

## 4. Run Manifest

### 4.1 Purpose

Capture execution provenance for reproducibility and regression tracking (WP6.4).

### 4.2 Schema (schema_version: 1)

```json
{
  "schema_version": 1,
  "run_id": "run-1702387200000-123-a1b2c3d4",
  "started_at": "2026-12-12T09:00:00.123Z",
  "dataset": {
    "dataset_id": "ogk-core",
    "version": "1.0.0",
    "task_count": 11,
    "tasks_hash": "fnv1a64:a1b2c3d4e5f67890"
  },
  "model": {
    "configured": "llama3.1"
  },
  "agent_config": {
    "max_steps": 10,
    "max_tool_calls": 20,
    "chat_options": {
      "temperature": null,
      "seed": null,
      "top_p": null,
      "num_ctx": null,
      "max_tokens": null,
      "stop": []
    },
    "loop": {
      "generic_warning": 3,
      "generic_critical": 5,
      "ping_pong_warning_cycles": 2,
      "ping_pong_critical_cycles": 3
    },
    "context_warning_ratio": 0.8
  },
  "tools": {
    "allowlist": ["calculator", "write_file", "read_file", "memory_save", "memory_search"]
  },
  "skills": {
    "directory": "skills",
    "count": 0,
    "fingerprint": "fnv1a64:0000000000000000"
  },
  "git_commit": "a1b2c3d4e5f67890..." | null,
  "platform": {
    "os": "linux",
    "arch": "x86_64"
  }
}
```

### 4.3 Field Notes

| Field | Description |
|-------|-------------|
| `schema_version` | Manifest schema version (independent of trajectory schema) |
| `run_id` | Matches explicit or generated run ID |
| `started_at` | UTC ISO-8601 with milliseconds |
| `dataset` | `null` if no dataset info provided; otherwise includes FNV-1a hash of canonical task serialization |
| `model.configured` | Configured model label only — **not** verified model |
| `chat_options` | Unconfigured options serialized as `null` (not `0` or `false`) |
| `tools.allowlist` | Effective allowlist (default tools if config empty) |
| `skills.fingerprint` | FNV-1a hash of sorted (name, content) pairs; empty string hash if no skills |
| `git_commit` | Compile-time `OGK_GIT_COMMIT` macro; `null` if unavailable |
| `platform` | OS and architecture at runtime |

### 4.4 Hashing: FNV-1a 64-bit

- **Algorithm**: Fowler–Noll–Vo 1a, 64-bit
- **Purpose**: Change detection only — **not cryptographic**
- **Tasks hash**: FNV-1a over concatenated `TaskDefinition::to_json()` dumps (sorted by task order), separated by `\0`
- **Skills fingerprint**: FNV-1a over sorted (filename, content) pairs, separated by `\0`
- **Prefix**: `fnv1a64:` + 16 hex digits

### 4.5 Git Commit Provenance

- Provided via CMake `OGK_GIT_COMMIT` definition at configure time
- Uses `git rev-parse HEAD` if `.git` exists
- Empty string → serialized as `null`
- **Advisory only** — may differ from runtime HEAD; WP6.4 treats as advisory

### 4.6 Security

**Never** included in manifest:
- `base_url`
- API keys, secrets, tokens, passwords
- Environment variables
- Any sensitive configuration

---

## 5. Benchmark Example

### 5.1 Target

`ogk_benchmark` (built when `OGK_BUILD_EXAMPLES=ON`)

### 5.2 Source

`examples/benchmark.cpp`

### 5.3 Usage

```bash
# Build
cmake -S . -B build -DOGK_BUILD_EXAMPLES=ON
cmake --build build --config Release

# Run (requires Ollama server)
./build/ogk_benchmark [dataset_path] [output_root] [model]

# Defaults:
#   dataset_path:  benchmarks/ogk-core/dataset.json
#   output_root:   benchmark_results
#   model:         llama3.1 (or $OGK_MODEL)
```

### 5.4 Configuration

- `temperature = 0`
- `seed = 42` (where supported by Ollama API)
- **Note**: Temperature 0 and fixed seed do **not** guarantee deterministic output across models or Ollama versions.

### 5.5 Output

```
benchmark_results/
  run-<timestamp>/
    run_manifest.json
    batch_summary.json
    trajectory_<task_id>.json
  workspaces/
    <run_id>/
      <task_id>/
```

---

## 6. API Additions

### 6.1 `TaskDefinition::to_json()`

```cpp
struct TaskDefinition {
    // ... existing fields ...
    [[nodiscard]] nlohmann::json to_json() const;
};
```

Returns canonical JSON representation for hashing.

### 6.2 `DatasetInfo`

```cpp
struct DatasetInfo {
    std::string dataset_id;
    std::string version;
};
```

### 6.3 `BatchRunner::set_dataset_info()`

```cpp
class BatchRunner {
public:
    void set_dataset_info(DatasetInfo info);
    // ...
};
```

### 6.4 `HarnessRunner::config()`

```cpp
class HarnessRunner {
public:
    [[nodiscard]] const HarnessConfig& config() const noexcept;
    // ...
};
```

### 6.5 `is_valid_workspace_id()`

```cpp
namespace ogk::harness {
    [[nodiscard]] bool is_valid_workspace_id(std::string_view id);
}
```

---

## 7. Testing

### 7.1 F1: Validation Tests

- `is_valid_workspace_id` accepts valid IDs (alphanumeric, punctuation, hidden-style, generated)
- Rejects: empty, dot-only, trailing dot, path separators, colon, reserved Windows names (with/without extension), control chars, length > 255
- `TaskLoader` uses unified validation
- `HarnessConfig::run_id` and `set_run_id()` use unified validation
- `HarnessRunner::run_task()` validates task_id
- `Trajectory::save_to_file()` validates task_id

### 7.2 F2: Run ID Lifecycle Tests

| Test | Description |
|------|-------------|
| F2-A (no explicit ID) | Exception → runner restores auto-generate mode |
| F2-A (explicit ID) | Exception → explicit ID preserved |
| F2-B | Explicit run_id used for all batch tasks; preserved after batch |
| F2-C | Reused runner → different auto run_ids per batch; task workspace isolation |

### 7.3 Dataset Tests

- Loads `benchmarks/ogk-core/dataset.json` successfully
- 11 tasks, unique IDs
- Difficulty map covers all 11 tasks
- 5 easy, 4 medium, 2 hard
- `task_count` matches actual
- All evaluation scripts valid

### 7.4 Output Isolation Tests

- Two runs → separate output directories, both exist
- Second run into existing directory → throws
- Directory with only trajectory files → blocks second run
- First run artifacts preserved

### 7.5 Manifest Tests

- All required fields present
- `run_id` matches explicit ID
- `tasks_hash` stable for same input
- `tasks_hash` changes when instruction changes
- Chat options unconfigured → `null`
- Skills fingerprint changes with content
- Empty skills → count 0, stable fingerprint
- `git_commit` null or string
- No `base_url`, API keys, secrets
- Manifest shows configured model, not verified

---

## 8. CMake & CI Integration

### 8.1 Compile Definitions

- `OGK_GIT_COMMIT` — injected into `ogk_agent_options` interface target
- `OGK_TEST_DATASET_DIR` — provided to `ogk_harness_tests` for dataset path resolution

### 8.2 Example Targets

- `ogk_phase5_benchmark` — legacy Phase 5 example
- `ogk_benchmark` — new WP6.2 benchmark example

### 8.3 CI Requirements

- Build with `OGK_BUILD_EXAMPLES=ON`
- Dataset file read from repository (not generated)
- Mock HTTP integration tests preserved
- No real Ollama calls in CI

---

## 9. Limitations & Future Work (WP6.4+)

### 9.1 Known Limitations

- **Manifest is advisory** — `git_commit` is configure-time, not runtime
- **FNV-1a is not cryptographic** — suitable for change detection only
- **Temperature 0 + seed ≠ determinism** — model-dependent behavior
- **Regression comparison** — implemented in WP6.4 (`ogk_compare`, see §13)
- **No dashboard/database** — WP6.5 will add persistence layer
- **Sequential batch only** — parallel execution not supported

### 9.2 WP6.4 (Implemented, §13)

- Regression comparison tool (manifest diff, trajectory diff)
- Pass/fail delta reporting
- Performance regression thresholds

### 9.3 WP6.5 (Planned)

- Benchmark database (SQLite/PostgreSQL)
- Web dashboard for run history
- Historical trend analysis
- API for CI/CD integration

---

## 10. File Inventory

### New Files

| Path | Purpose |
|------|---------|
| `benchmarks/README.md` | Dataset documentation |
| `benchmarks/ogk-core/dataset.json` | 11-task core benchmark |
| `examples/benchmark.cpp` | Benchmark example |
| `docs/phase-6-design.md` | This document |

### Modified Files

| Path | Changes |
|------|---------|
| `include/ogk/harness/task_definition.hpp` | `is_valid_workspace_id()` declaration, `TaskDefinition::to_json()` |
| `src/harness/task_definition.cpp` | `is_valid_workspace_id()` implementation, `to_json()` |
| `include/ogk/harness/harness_runner.hpp` | `config()` accessor |
| `src/harness/harness_runner.cpp` | Uses `is_valid_workspace_id` for validation |
| `include/ogk/harness/batch_runner.hpp` | `DatasetInfo`, `set_dataset_info()` |
| `src/harness/batch_runner.cpp` | Output guard, manifest writer, FNV-1a |
| `src/harness/trajectory.cpp` | Validates task_id in `save_to_file()` |
| `tests/harness_tests.cpp` | F1, F2, dataset, output isolation, manifest tests |
| `CMakeLists.txt` | `OGK_GIT_COMMIT`, `OGK_TEST_DATASET_DIR`, `ogk_benchmark` target |

---

## 11. Migration Notes

### From WP6.1

- No breaking changes to public API signatures
- `BatchRunner::run()` signature unchanged
- Existing tests pass with updated validation logic
- `phase5_benchmark` example preserved

### Validation Strictness

Previously accepted IDs like `CON`, `a.`, `task@1` are now rejected. Update any hardcoded test IDs accordingly.

---

## 12. WP6.3 Richer Functional Evaluators

The `FunctionalEvaluator` DSL gains response predicates that inspect
`EvaluationContext::final_response` directly, without reading workspace files:

- `response_contains("text")` — the exact text occurs in the final response.
- `response_not_contains("text")` — the exact text does not occur.
- `response_equals("text")` — the complete final response equals the text.

Rules:

- Matching is exact and case-sensitive; the final response is never trimmed
  or normalized.
- Empty arguments are an evaluation ERROR for all three predicates.
- The full expression is validated before evaluation (workspace paths and
  empty arguments), so a malformed branch is an ERROR even when
  short-circuiting would skip it.
- Response-only expressions work with `environment == nullptr`; any
  expression containing a file predicate requires an Environment and is an
  ERROR without one.
- FAIL results identify the failed predicate, e.g.
  `Functional check failed: response_contains("42")`.
- Operator precedence (`!` > `&&` > `||`), parentheses, string escapes,
  `std::bad_alloc` propagation, and all existing file predicates/tasks are
  unchanged.

Example (ogk-core `status-reply`, added in WP6.3):

```
response_contains("42") && response_contains("done")
```

---

## 13. WP6.4 Regression Comparison Tool

### 13.1 Purpose and Architecture

`ogk_compare` compares two benchmark run directories (a baseline and a
candidate) and reports whether the candidate regressed. It reuses the
existing run artifacts unchanged — manifest schema v1, batch summary and
trajectory schema v1 are read, never modified.

- Library: `ogk::harness` comparison API in
  `include/ogk/harness/comparison.hpp` /
  `src/harness/comparison.cpp` (part of `ogk_agent` since WP6.4):
  loading/validation, `compare_runs()`, `comparison_report_to_json()`,
  `comparison_report_to_text()`, `comparison_exit_code()`,
  `write_comparison_report_json()`, `ComparisonThresholds`,
  `ComparisonError`.
- CLI: `tools/ogk_compare.cpp`, built as the `ogk_compare` executable when
  `OGK_BUILD_EXAMPLES=ON`. The library holds all comparison logic; the CLI
  only parses arguments and prints/writes the report.
- Tests: `tests/comparison_tests.cpp` (`ogk_comparison_tests`) plus
  `tests/run_compare_tests.py` (`ogk_compare_cli_tests`, registered when
  examples are built) for CLI exit codes. Fixtures are generated in
  temporary directories; no Ollama server is required.

### 13.2 Input Validation

Each run directory must contain `run_manifest.json` and
`batch_summary.json`, plus one `trajectory_<task_id>.json` per task
(discovered by filename pattern, matched by the `task_id` field inside —
file order is irrelevant). Failures raise `ComparisonError` (CLI exit 2):

- missing directory/file, unreadable or malformed JSON;
- manifest/trajectory `schema_version` other than 1;
- missing required manifest fields (schema §4.2), batch-summary counts, or
  metric fields (metrics may be `null`, but the key must be present);
- `dataset` may be `null` (valid WP6.2 output) but then a compatibility
  warning is recorded;
- duplicate `task_id`, invalid evaluation status string, negative or
  non-numeric metric values;
- trajectory-file count differing from `batch_summary.total_tasks` —
  tolerated only when `export_failures > 0` (with a warning), because
  `BatchRunner` can legitimately fail to export a trajectory.

A trajectory whose `evaluation` is `null` or absent is **not** a load
error: it is counted as `ERROR` (matching `compute_batch_summary`
semantics), flagged `has_evaluation: false`, and noted in the task's
changes. Missing optional trajectory fields (`model`, `success`,
`termination_reason`, `total_tokens`, `total_time_ms`, `steps`, `error`)
are recorded per task under `missing_fields` instead of failing the load.

### 13.3 Manifest Diff

Compared fields, each reported with baseline/candidate values and a
category: `schema_version`, `run_id`, `started_at` (metadata);
`dataset.dataset_id`, `dataset.version`, `dataset.task_count`,
`dataset.tasks_hash` (dataset); `model.configured`, `agent_config` (whole
object), `tools.allowlist`, `skills.count`, `skills.fingerprint`
(configuration); `platform.os`, `platform.arch` (environment);
`git_commit` (provenance).

Rules:

- `run_id`/`started_at` differences are expected per run and are never a
  regression.
- Any non-metadata difference adds a **compatibility warning** explaining
  that the runs may not be directly comparable; comparison still proceeds.
  Manifest differences alone never set exit code 1.
- `git_commit` is advisory provenance only (§4.5): a difference warns but
  is not treated as proof of different runtime code.
- A `null` dataset on one side produces `null` dataset-field diffs plus an
  explicit "dataset metadata missing" warning.

### 13.4 Task Status and Trajectory Diff

Tasks are matched by `task_id`. Status ranking is
`PASS < FAIL < ERROR` (a missing evaluation ranks as `ERROR`):

| Transition | Category |
|---|---|
| candidate rank < baseline rank (incl. FAIL/ERROR → PASS) | improvement |
| candidate rank > baseline rank (PASS → FAIL/ERROR, FAIL → ERROR) | regression |
| equal ranks | unchanged |
| only in candidate / only in baseline | added / removed |

The summary reports PASS/FAIL/ERROR counts per run plus `PASS->FAIL`,
`PASS->ERROR`, `FAIL->ERROR`, `ERROR->FAIL`, improved-to-pass, unchanged,
regression and improvement totals. FAIL and ERROR are never merged in
per-task reporting.

Per task, the report lists human-readable changes for: evaluation status,
model, success flag, termination reason, `total_time_ms` and
`total_tokens` (with signed percent when both sides present and baseline
> 0), step count, tool-action count, tool-result count, tool-result
status counts, candidate-only errors, and evaluation-message changes.
Assistant text and serialized tool results are never copied into the
report (evaluation messages are truncated to 200 characters).

### 13.5 Performance Thresholds

Metrics: `average_task_time_ms`, `average_llm_latency_ms` (doubles) and
`total_tokens` (from `batch_summary.json`). For each metric the report
shows baseline, candidate, absolute delta and
`delta_percent = (candidate - baseline) / baseline * 100`.
An **increase** is worse for all three (time/tokens are costs).
A metric is a regression only when `delta_percent` is **strictly greater**
than its threshold (exactly at the threshold passes).

Thresholds are CLI-configurable percentages (finite, ≥ 0; invalid values
are exit 2), defaulting to **10** each:

```
--max-task-time-percent <pct>    (average_task_time_ms)
--max-llm-latency-percent <pct>  (average_llm_latency_ms)
--max-token-percent <pct>        (total_tokens)
```

Non-evaluation rules (never guess):

- **Task-set comparability gates every aggregate metric.** Metrics are
  evaluated only when both runs loaded every trajectory their
  `batch_summary.json` reports, **neither run reports any export
  failures** (`export_failures` must be 0 — a positive count makes
  artifact completeness untrusted even if loaded counts match the
  summary), **and** the loaded
  `task_id` sets are identical (order does not matter). Equal task counts
  with different task IDs (e.g. baseline A,B,C vs candidate A,B,D) are not
  comparable, and neither are differing counts. When either run is
  incomplete because of export failures, the true task set is unknown —
  matching loaded IDs are not enough — so comparability is reported as
  unconfirmable. In all non-comparable cases every metric has
  `evaluated: false`, `regression: false` and an explanatory note; the
  baseline/candidate values and deltas are still shown as reference-only
  numbers and must not be read as a regression verdict. Per-task status
  comparison is unaffected: a common task that worsens still sets exit 1.
  The report exposes this via `task_sets_comparable` /
  `task_set_comparability_note` and the JSON `task_set_comparability`
  object (`comparable`, `note`, loaded `baseline_task_ids` /
  `candidate_task_ids`, `added_tasks`, `removed_tasks`). This is an
  additive extension of report schema v1; existing fields are unchanged.
- A metric missing (`null`) on either side is `evaluated: false`;
  baseline `0` with candidate `0` evaluates to 0%, with candidate > 0 the
  percent is undefined and the metric is not evaluated; `null` is never
  treated as 0.

### 13.6 Reports and Exit Codes

Human-readable text (default) and machine-readable JSON
(`--format json`, `--json-output <path>`) share the same
`ComparisonReport`. The JSON report has its own `schema_version: 1` and
contains baseline/candidate run info, thresholds, `manifest_differences`
(field/category/baseline/candidate), compatibility warnings, the status
summary, per-task comparisons (category, statuses, snapshots, changes),
added/removed tasks, `task_set_comparability`, performance metrics,
warnings, `overall_result`
(`"regression"` | `"no_regression"`) and `has_regression`.
`--json-output` creates the output file **exclusively** (Windows
`CREATE_NEW`, POSIX `O_CREAT|O_EXCL`), so creation is atomic: there is no
check-then-open race window, an existing file (including one created
concurrently by another process) is never modified, and simultaneous
writers to the same path yield exactly one success. The report is
serialized before the file is created, and a write/close failure removes
the partially written file before reporting the error (exit 2), so a
previous report is never destroyed and no partial file masquerades as a
valid report. No secrets are included: manifests
never contain credentials (§4.6) and trajectory free text is excluded.

Exit codes:

| Code | Meaning |
|---|---|
| 0 | Comparison completed; no task regression and no metric over threshold |
| 1 | Regression detected (any task worsened, or any metric over threshold) |
| 2 | Input/configuration/runtime error (bad directory, invalid args/thresholds, unwritable output) |

### 13.7 Usage

```bash
cmake -S . -B build -DOGK_BUILD_EXAMPLES=ON
cmake --build build --config Release

./build/ogk_compare <baseline_dir> <candidate_dir>
./build/ogk_compare run-v1 run-v2 --format json --json-output report.json
./build/ogk_compare run-v1 run-v2 --max-task-time-percent 20 --max-token-percent 5
```

### 13.8 Limitations

- Aggregate timing on shared/virtualized machines is noisy; treat small
  performance deltas near the threshold as advisory.
- Only `batch_summary.json` aggregates are compared for performance;
  per-task time/token changes are reported in the trajectory diff but do
  not affect thresholds or the exit code.
- Status ranking treats ERROR as worse than FAIL; a FAIL → ERROR change
  counts as a regression even though both are non-passing.
- The comparator validates schema v1 artifacts only; future schema
  versions must extend the loader deliberately.
- No history/database: WP6.5 remains the place for trend storage.

---

*End of Phase 6 Design Specification (through WP6.4)*