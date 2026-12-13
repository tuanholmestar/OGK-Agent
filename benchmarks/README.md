# OGK Benchmark Datasets

This directory contains benchmark datasets for evaluating the OGK Agent Framework.

## ogk-core

The core benchmark dataset (`ogk-core/dataset.json`) contains 11 tasks designed to test fundamental agent capabilities:

### Task Overview

| ID | Difficulty | Capability Tested |
|----|------------|-------------------|
| calc-plain | easy | Basic calculator tool usage |
| status-reply | easy | Response predicates (response_contains) |
| write-exact | easy | Exact file write + file_equals evaluation |
| write-read-back | easy | Write file + keyword recall |
| memory-recall | easy | Memory save/search + keyword recall |
| calc-to-file | medium | Calculator + file write + file_equals |
| transform-copy | medium | Read file + transform + write + file_equals |
| memory-two-facts | medium | Multi-fact memory + synthesis + file_contains |
| conditional-fix | medium | Conditional file read/write + file_equals |
| report-builder | hard | Multi-calculation + structured report + file_contains |
| journal-synthesis | hard | Multi-memory recall + synthesis + file_contains |

### Difficulty Distribution

- **Easy (5)**: calc-plain, status-reply, write-exact, write-read-back, memory-recall
- **Medium (4)**: calc-to-file, transform-copy, memory-two-facts, conditional-fix
- **Hard (2)**: report-builder, journal-synthesis

### Running the Benchmark

```bash
# Build with examples enabled
cmake -S . -B build -DOGK_BUILD_EXAMPLES=ON
cmake --build build --config Release

# Run benchmark example (requires Ollama server)
./build/ogk_benchmark
```

The benchmark example (`examples/benchmark.cpp`) loads this dataset, generates a run ID, executes all tasks, and produces:

- `run_manifest.json` — Provenance metadata (schema version, run ID, dataset hash, model config, git commit, etc.)
- `batch_summary.json` — Aggregate metrics (pass/fail/error counts, success rates, timing)
- `trajectory_<task_id>.json` — Per-task execution traces

### Evaluation Notes

- Tasks use only the built-in tools: `calculator`, `write_file`, `read_file`, `memory_save`, `memory_search`
- Functional evaluations may also check the final response directly with `response_contains(...)`, `response_not_contains(...)`, and `response_equals(...)` (exact, case-sensitive; combinable with file predicates via `!`, `&&`, `||`)
- No shell, internet, or time tools are required
- Temperature should be set to 0 for reproducibility (configured in the example)
- Seed is fixed where supported by the Ollama API
- **Note**: Temperature 0 and fixed seed do not guarantee deterministic output across all models or Ollama versions

### Dataset Schema

The dataset uses the unified TaskLoader format (object with `tasks` array). Metadata fields under `dataset` are informational and ignored by TaskLoader.

```json
{
  "dataset": {
    "dataset_id": "ogk-core",
    "name": "OGK Core Benchmark",
    "version": "1.0.0",
    "description": "...",
    "task_count": 11,
    "difficulties": { "task-id": "easy|medium|hard" }
  },
  "tasks": [ ... ]
}
```

### Validation

All task IDs pass the unified workspace ID validation (`is_valid_workspace_id`):
- Non-empty, ≤255 chars
- Chars in `[A-Za-z0-9._-]`
- Not dot-only, no trailing dot
- Stem before first dot not a reserved Windows name (CON, PRN, AUX, NUL, COM1-9, LPT1-9)