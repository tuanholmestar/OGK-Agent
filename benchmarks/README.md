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

### Comparing Two Runs (WP6.4)

After running the benchmark twice (baseline and candidate), compare the two
run directories with `ogk_compare`. It reads `run_manifest.json`,
`batch_summary.json` and every `trajectory_<task_id>.json` in each
directory — the run artifacts are never modified.

```bash
# Build (includes ogk_compare when examples are enabled)
cmake -S . -B build -DOGK_BUILD_EXAMPLES=ON
cmake --build build --config Release

# Human-readable report
./build/ogk_compare benchmark_results/run-<baseline> benchmark_results/run-<candidate>

# JSON report on stdout and to a file (file must not already exist)
./build/ogk_compare <baseline_dir> <candidate_dir> --format json --json-output report.json

# Custom performance thresholds (percent increase tolerated, default 10 each)
./build/ogk_compare <baseline_dir> <candidate_dir> \
    --max-task-time-percent 20 \
    --max-llm-latency-percent 15 \
    --max-token-percent 5
```

**What the report shows**

- **Manifest differences** — model, dataset id/version/`tasks_hash`, agent
  config, tool allowlist, skills fingerprint, platform and git commit,
  each tagged metadata/dataset/configuration/environment/provenance.
  Differences produce compatibility *warnings* (the runs may not be
  directly comparable) but never block the comparison and never count as
  a regression by themselves. `run_id`/`started_at` differences are
  expected metadata. `git_commit` is advisory provenance only.
- **Status delta** — PASS/FAIL/ERROR counts per run and the transitions
  between them. A task that worsens (PASS→FAIL, PASS→ERROR, FAIL→ERROR)
  is a **regression**; one that improves (→PASS, ERROR→FAIL) is an
  improvement; tasks present in only one run are listed as added/removed.
  A trajectory with no evaluation counts as ERROR and is flagged.
- **Trajectory changes per task** — evaluation status, termination
  reason, time/tokens (with %), step and tool usage changes. Raw
  assistant text and tool results are never dumped into the report.
- **Performance** — `average_task_time_ms`, `average_llm_latency_ms` and
  `total_tokens` from `batch_summary.json`, each with baseline, candidate,
  absolute delta and `delta % = (candidate − baseline) / baseline × 100`.
  An increase strictly above the configured threshold is a performance
  regression; exactly at the threshold passes. Missing (`null`) metrics
  are never treated as 0 and are reported as not evaluated. Aggregate
  metrics are evaluated **only** when both runs are fully loaded (no missing
  trajectories and zero reported export failures) and contain exactly the same `task_id` set —
  equal counts with different tasks (A,B,C vs A,B,D) do not count.
  Otherwise every metric is shown for reference but marked
  `evaluated: false` with a "not comparable" note, and the text/JSON
  report states the task-set comparability verdict. JSON output files are
  created exclusively (atomic create-new), so an existing report is never
  overwritten, even by concurrent writers.

**Exit codes** (useful in CI)

| Code | Meaning |
|---|---|
| 0 | No regression beyond thresholds |
| 1 | Regression: a task worsened, or a metric exceeded its threshold |
| 2 | Error: missing/invalid run data, bad arguments, or unwritable output |

Example: baseline average task time 1000 ms, candidate 1200 ms →
`+20%`. With the default 10% threshold this is a regression (exit 1);
with `--max-task-time-percent 25` it passes (exit 0).

See [Phase 6 Design §13](../docs/phase-6-design.md#13-wp64-regression-comparison-tool)
for the full report schema and semantics.

### Benchmark History (WP6.5)

Record finished runs in a SQLite history database and query trends or
generate a dashboard with `ogk_history` (built with examples enabled).
Import is transactional and idempotent for identical artifacts; the same
`run_id` with different content is rejected, never overwritten. Raw
trajectory step text is not stored — only sanitized per-task snapshots,
so the dashboard and JSON output contain no thought/secrets.

```bash
# Record a run (creates the database), then inspect history in CI
./build/ogk_history import benchmark_results/run-<id> --database ogk_history.db

# Human-readable listing / details / overview
./build/ogk_history list --database ogk_history.db
./build/ogk_history show <run_id> --database ogk_history.db
./build/ogk_history overview --database ogk_history.db

# Trend analysis as stable JSON (schema_version 1) for CI systems
./build/ogk_history trend --database ogk_history.db --format json

# Standalone dashboard (single HTML file, no server, no network;
# refuses to overwrite an existing file)
./build/ogk_history dashboard --database ogk_history.db --output dashboard.html
```

Filters: `--dataset`, `--model`, `--from`, `--to` on `list`/`trend`
(chronological by `started_at`). Trend transitions report per-metric
deltas (missing metrics stay `null`, never 0) and are marked
`comparable` only when dataset id/version/`tasks_hash`, the task set and
artifact completeness all match — otherwise deltas are reference-only
with warnings, and no regression verdict is produced (that remains
`ogk_compare`'s job). Exit codes: 0 success, 2 invalid input /
duplicate-with-different-content / unknown run, 3 runtime/database
error. Read commands fail (exit 3) on a missing database instead of
creating an empty one. `ogk_benchmark` itself is unchanged and does not
auto-import, so benchmark results never depend on the history database.

See [Phase 6 Design §14](../docs/phase-6-design.md#14-wp65-benchmark-history-dashboard--cicd-interface)
for the schema, JSON API, and limitations.