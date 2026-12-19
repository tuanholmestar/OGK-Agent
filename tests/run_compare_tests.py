#!/usr/bin/env python3
"""CLI tests for ogk_compare (WP6.4): exit codes, formats, argument errors.

Usage: run_compare_tests.py <path-to-ogk_compare>
Fixtures are generated in a temporary directory; no Ollama required.
"""

import json
import subprocess
import sys
import tempfile
from pathlib import Path

from _ogk_paths import resolve_executable


def manifest(run_id, task_count=1):
    return {
        "schema_version": 1,
        "run_id": run_id,
        "started_at": "2026-12-12T09:00:00.000Z",
        "dataset": {
            "dataset_id": "ogk-core",
            "version": "1.0.0",
            "task_count": task_count,
            "tasks_hash": "fnv1a64:0123456789abcdef",
        },
        "model": {"configured": "fake-model"},
        "agent_config": {"max_steps": 10},
        "tools": {"allowlist": ["calculator"]},
        "skills": {"directory": "skills", "count": 0,
                   "fingerprint": "fnv1a64:0000000000000000"},
        "git_commit": "abc123",
        "platform": {"os": "linux", "arch": "x86_64"},
    }


def trajectory(task_id, status, total_time_ms=100):
    return {
        "schema_version": 1,
        "task_id": task_id,
        "model": "fake-model",
        "success": status == "PASS",
        "termination_reason": "Completed",
        "total_tokens": 1000,
        "total_time_ms": total_time_ms,
        "error": None,
        "steps": [],
        "evaluation": {"status": status, "message": status, "score": None},
    }


def write_run(directory, run_id, trajectories, avg_time=1000.0):
    directory.mkdir(parents=True)
    counts = {"PASS": 0, "FAIL": 0, "ERROR": 0}
    for traj in trajectories:
        counts[traj["evaluation"]["status"]] += 1
    summary = {
        "total_tasks": len(trajectories),
        "passed": counts["PASS"],
        "failed": counts["FAIL"],
        "errors": counts["ERROR"],
        "overall_success_rate": None,
        "evaluable_success_rate": None,
        "average_task_time_ms": avg_time,
        "average_llm_latency_ms": 200.0,
        "total_tokens": 5000,
        "tasks_with_token_usage": len(trajectories),
        "export_failures": 0,
    }
    (directory / "run_manifest.json").write_text(
        json.dumps(manifest(run_id, len(trajectories))))
    (directory / "batch_summary.json").write_text(json.dumps(summary))
    for traj in trajectories:
        (directory / f"trajectory_{traj['task_id']}.json").write_text(json.dumps(traj))


def run_cli(exe, *args):
    return subprocess.run([exe, *args], capture_output=True, text=True)


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def main():
    exe = resolve_executable(sys.argv[1])
    failures = []

    def test(name, fn):
        try:
            fn()
            print(f"[PASS] {name}")
        except Exception as error:  # noqa: BLE001 - report and continue
            print(f"[FAIL] {name} - {error}")
            failures.append(name)

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        base = root / "base"
        cand_ok = root / "cand_ok"
        cand_fail = root / "cand_fail"
        cand_slow = root / "cand_slow"
        write_run(base, "run-base", [trajectory("task-a", "PASS")])
        write_run(cand_ok, "run-cand", [trajectory("task-a", "PASS")])
        write_run(cand_fail, "run-cand", [trajectory("task-a", "FAIL")])
        write_run(cand_slow, "run-cand", [trajectory("task-a", "PASS")], avg_time=1300.0)
        base_two = root / "base_two"
        cand_diff_set = root / "cand_diff_set"
        write_run(base_two, "run-base",
                  [trajectory("task-a", "PASS"), trajectory("task-b", "PASS")])
        # Same task count (2) and much slower aggregates, but a different
        # task set (task-z instead of task-b): must not be a verdict.
        write_run(cand_diff_set, "run-cand",
                  [trajectory("task-a", "PASS"), trajectory("task-z", "PASS")],
                  avg_time=3000.0)

        def no_regression_exit_0():
            result = run_cli(exe, str(base), str(cand_ok))
            check(result.returncode == 0, f"expected 0 got {result.returncode}: {result.stderr}")
            check("no regression" in result.stdout, "text report mentions result")

        def task_regression_exit_1():
            result = run_cli(exe, str(base), str(cand_fail))
            check(result.returncode == 1, f"expected 1 got {result.returncode}")
            check("REGRESSION" in result.stdout, "text report flags regression")

        def perf_regression_exit_1_and_threshold_override():
            result = run_cli(exe, str(base), str(cand_slow))
            check(result.returncode == 1, f"expected 1 got {result.returncode}")
            relaxed = run_cli(exe, str(base), str(cand_slow),
                              "--max-task-time-percent", "50")
            check(relaxed.returncode == 0,
                  f"relaxed threshold expected 0 got {relaxed.returncode}")

        def different_task_set_same_count_not_a_verdict():
            result = run_cli(exe, str(base_two), str(cand_diff_set))
            check(result.returncode == 0,
                  f"different task set must exit 0 got {result.returncode}")
            check("NOT COMPARABLE" in result.stdout, "text flags comparability")
            as_json = run_cli(exe, str(base_two), str(cand_diff_set),
                              "--format", "json")
            parsed = json.loads(as_json.stdout)
            check(parsed["task_set_comparability"]["comparable"] is False,
                  "json comparable=false")
            for metric in parsed["performance"]:
                check(metric["evaluated"] is False and metric["regression"] is False,
                      f"metric must not be evaluated: {metric['name']}")

        def json_format_stdout():
            result = run_cli(exe, str(base), str(cand_fail), "--format", "json")
            check(result.returncode == 1, f"expected 1 got {result.returncode}")
            parsed = json.loads(result.stdout)
            check(parsed["schema_version"] == 1, "schema version")
            check(parsed["overall_result"] == "regression", "overall_result")

        def json_output_file_and_no_overwrite():
            out = root / "report.json"
            result = run_cli(exe, str(base), str(cand_ok), "--json-output", str(out))
            check(result.returncode == 0, f"expected 0 got {result.returncode}")
            parsed = json.loads(out.read_text())
            check(parsed["schema_version"] == 1, "file schema version")
            again = run_cli(exe, str(base), str(cand_ok), "--json-output", str(out))
            check(again.returncode == 2, f"overwrite must exit 2 got {again.returncode}")
            check("already exists" in again.stderr, "overwrite error message")

        def missing_directory_exit_2():
            result = run_cli(exe, str(root / "missing"), str(cand_ok))
            check(result.returncode == 2, f"expected 2 got {result.returncode}")
            check(result.stderr.strip() != "", "error message on stderr")

        def invalid_arguments_exit_2():
            for args in ((), (str(base),), (str(base), str(cand_ok), "extra"),
                         (str(base), str(cand_ok), "--bogus"),
                         (str(base), str(cand_ok), "--format", "yaml"),
                         (str(base), str(cand_ok), "--max-token-percent", "abc"),
                         (str(base), str(cand_ok), "--max-token-percent", "-5")):
                result = run_cli(exe, *args)
                check(result.returncode == 2,
                      f"args {args}: expected 2 got {result.returncode}")

        def help_exit_0():
            result = run_cli(exe, "--help")
            check(result.returncode == 0, f"expected 0 got {result.returncode}")
            check("ogk_compare" in result.stdout, "usage printed")

        for name, fn in [
            ("no regression exits 0", no_regression_exit_0),
            ("task regression exits 1", task_regression_exit_1),
            ("performance regression exits 1, threshold override works",
             perf_regression_exit_1_and_threshold_override),
            ("same count but different task set is not comparable",
             different_task_set_same_count_not_a_verdict),
            ("--format json emits parseable report", json_format_stdout),
            ("--json-output writes once and refuses overwrite",
             json_output_file_and_no_overwrite),
            ("missing directory exits 2", missing_directory_exit_2),
            ("invalid arguments exit 2", invalid_arguments_exit_2),
            ("--help exits 0", help_exit_0),
        ]:
            test(name, fn)

    if failures:
        print(f"SOME TESTS FAILED ({len(failures)})")
        return 1
    print("ALL TESTS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
