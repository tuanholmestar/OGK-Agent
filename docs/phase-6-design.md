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
    "task_count": 10,
    "difficulties": {
      "calc-plain": "easy",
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
    "task_count": 10,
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
- 10 tasks, unique IDs
- Difficulty map covers all 10 tasks
- 4 easy, 4 medium, 2 hard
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
- **No regression comparison** — WP6.4 will implement comparison tool
- **No dashboard/database** — WP6.5 will add persistence layer
- **Sequential batch only** — parallel execution not supported

### 9.2 WP6.4 (Planned)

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
| `benchmarks/ogk-core/dataset.json` | 10-task core benchmark |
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

*End of Phase 6 Design Specification (through WP6.3)*