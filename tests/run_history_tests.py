#!/usr/bin/env python3
"""CLI tests for ogk_history (WP6.5): exit codes, JSON purity, no-overwrite.

Usage: run_history_tests.py <path-to-ogk_history>
Fixtures are generated in a temporary directory; no Ollama required.
"""

import json
import subprocess
import sys
import tempfile
from pathlib import Path

from _ogk_paths import resolve_executable


def manifest(run_id, started_at, task_count=1, dataset="ogk-core", model="fake-model"):
    doc = {
        "schema_version": 1,
        "run_id": run_id,
        "started_at": started_at,
        "dataset": None if dataset is None else {
            "dataset_id": dataset,
            "version": "1.0.0",
            "task_count": task_count,
            "tasks_hash": "fnv1a64:0123456789abcdef",
        },
        "model": {"configured": model},
        "agent_config": {"max_steps": 10},
        "tools": {"allowlist": ["calculator"]},
        "skills": {"directory": "skills", "count": 0,
                   "fingerprint": "fnv1a64:0000000000000000"},
        "git_commit": "abc123",
        "platform": {"os": "linux", "arch": "x86_64"},
    }
    return doc


def trajectory(task_id, status):
    return {
        "schema_version": 1,
        "task_id": task_id,
        "model": "fake-model",
        "success": status == "PASS",
        "termination_reason": "Completed",
        "total_tokens": 1000,
        "total_time_ms": 100,
        "error": None,
        "steps": [{"step_id": 0, "assistant_text": "SECRET_MARKER",
                   "actions": [], "tool_results": []}],
        "evaluation": None if status == "NONE" else
                      {"status": status, "message": "ok", "score": None},
    }


def write_run(directory, run_id, started_at, tasks, avg_time=1000.0, model="fake-model"):
    directory.mkdir(parents=True)
    counts = {"PASS": 0, "FAIL": 0, "ERROR": 0}
    for _, status in tasks:
        counts["ERROR" if status == "NONE" else status] += 1
    total = len(tasks)
    summary = {
        "total_tasks": total,
        "passed": counts["PASS"],
        "failed": counts["FAIL"],
        "errors": counts["ERROR"],
        "overall_success_rate": counts["PASS"] / total if total else None,
        "evaluable_success_rate": None,
        "average_task_time_ms": avg_time,
        "average_llm_latency_ms": 200.0,
        "total_tokens": 5000 * total if total else None,
        "tasks_with_token_usage": total,
        "export_failures": 0,
    }
    (directory / "run_manifest.json").write_text(
        json.dumps(manifest(run_id, started_at, total, model=model)))
    (directory / "batch_summary.json").write_text(json.dumps(summary))
    for task_id, status in tasks:
        (directory / f"trajectory_{task_id}.json").write_text(
            json.dumps(trajectory(task_id, status)))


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
        db = root / "history.db"
        run1 = root / "run-1"
        run2 = root / "run-2"
        write_run(run1, "run-1", "2026-12-12T09:00:00.000Z",
                  [("task-a", "PASS"), ("task-b", "FAIL")])
        write_run(run2, "run-2", "2026-12-13T09:00:00.000Z",
                  [("task-a", "PASS"), ("task-b", "PASS")], avg_time=800.0)

        def help_exit_0():
            for args in (("--help",), ("import", "--help"), ("trend", "--help")):
                result = run_cli(exe, *args)
                check(result.returncode == 0, f"{args} expected 0 got {result.returncode}")
                check("ogk_history" in result.stdout, "usage mentions ogk_history")

        def import_list_show():
            result = run_cli(exe, "import", str(run1), "--database", str(db))
            check(result.returncode == 0, f"import exit {result.returncode}: {result.stderr}")
            check("run-1" in result.stdout, "import prints run id")
            again = run_cli(exe, "import", str(run1), "--database", str(db),
                            "--format", "json")
            check(again.returncode == 0, "identical re-import exits 0")
            parsed = json.loads(again.stdout)
            check(parsed["schema_version"] == 1, "import json schema_version")
            check(parsed["outcome"] == "already_exists", "duplicate outcome")
            listed = run_cli(exe, "list", "--database", str(db), "--format", "json")
            check(listed.returncode == 0, "list exit 0")
            parsed = json.loads(listed.stdout)
            check(parsed["schema_version"] == 1, "list schema_version")
            check(len(parsed["runs"]) == 1, "one run listed")
            check(parsed["runs"][0]["success_rate"] == 0.5, "success_rate 0.5")
            shown = run_cli(exe, "show", "run-1", "--database", str(db),
                            "--format", "json")
            check(shown.returncode == 0, "show exit 0")
            parsed = json.loads(shown.stdout)
            check(len(parsed["tasks"]) == 2, "two tasks in detail")
            check(parsed["run"]["run_id"] == "run-1", "detail run id")

        def trend_and_overview_json():
            result = run_cli(exe, "import", str(run2), "--database", str(db))
            check(result.returncode == 0, f"second import: {result.stderr}")
            trend = run_cli(exe, "trend", "--database", str(db), "--format", "json")
            check(trend.returncode == 0, "trend exit 0")
            parsed = json.loads(trend.stdout)
            check(parsed["schema_version"] == 1, "trend schema_version")
            check(len(parsed["points"]) == 2, "two trend points")
            check(len(parsed["transitions"]) == 1, "one transition")
            check(parsed["transitions"][0]["comparable"] is True, "comparable trend")
            check(abs(parsed["transitions"][0]["success_rate_delta"] - 0.5) < 1e-9,
                  "success delta +0.5")
            ov = run_cli(exe, "overview", "--database", str(db), "--format", "json")
            parsed = json.loads(ov.stdout)
            check(parsed["schema_version"] == 1, "overview schema_version")
            check(parsed["total_runs"] == 2, "overview runs")
            check(parsed["passed"] == 3 and parsed["failed"] == 1, "overview counts")
            # overall mean of per-run average_task_time_ms: (1000+800)/2.
            check(abs(parsed["average_task_time_ms"] - 900.0) < 1e-9, "overview mean time")

        def filters():
            by_model = run_cli(exe, "list", "--database", str(db),
                               "--model", "no-such-model", "--format", "json")
            check(json.loads(by_model.stdout)["runs"] == [], "model filter empty")
            by_dataset = run_cli(exe, "list", "--database", str(db),
                                 "--dataset", "ogk-core", "--format", "json")
            check(len(json.loads(by_dataset.stdout)["runs"]) == 2, "dataset filter")

        def invalid_args_exit_2():
            for args in ((), ("bogus",), ("import",), ("show",),
                         ("list", "--bogus"), ("list", "--format", "yaml"),
                         ("import", str(run1), "extra", "--database", str(db)),
                         ("dashboard", "--database", str(db))):
                result = run_cli(exe, *args)
                check(result.returncode == 2,
                      f"args {args}: expected 2 got {result.returncode}")

        def missing_database_and_run():
            missing = run_cli(exe, "list", "--database", str(root / "absent.db"))
            check(missing.returncode == 3,
                  f"missing db expected 3 got {missing.returncode}")
            check(not (root / "absent.db").exists(),
                  "read command must not create the database")
            shown = run_cli(exe, "show", "no-such-run", "--database", str(db))
            check(shown.returncode == 2, f"unknown run expected 2 got {shown.returncode}")

        def invalid_run_exit_2():
            bad = root / "bad-run"
            bad.mkdir()
            (bad / "run_manifest.json").write_text("{oops")
            (bad / "batch_summary.json").write_text("{}")
            result = run_cli(exe, "import", str(bad), "--database", str(db))
            check(result.returncode == 2,
                  f"malformed run expected 2 got {result.returncode}: {result.stderr}")
            check(result.stderr.strip() != "", "diagnostic on stderr")
            listed = run_cli(exe, "list", "--database", str(db), "--format", "json")
            check(len(json.loads(listed.stdout)["runs"]) == 2,
                  "failed import stored nothing")

        def dashboard_no_overwrite_and_sanitized():
            out = root / "dash.html"
            result = run_cli(exe, "dashboard", "--database", str(db),
                             "--output", str(out))
            check(result.returncode == 0, f"dashboard exit {result.returncode}: {result.stderr}")
            text = out.read_text()
            check("run-1" in text and "run-2" in text, "dashboard lists runs")
            check("SECRET_MARKER" not in text, "no trajectory step text in dashboard")
            again = run_cli(exe, "dashboard", "--database", str(db),
                            "--output", str(out))
            check(again.returncode == 3,
                  f"dashboard overwrite expected 3 got {again.returncode}")
            check("already exists" in again.stderr, "overwrite message")

        def json_stdout_is_pure():
            for args in (("list", "--format", "json"),
                         ("trend", "--format", "json"),
                         ("overview", "--format", "json")):
                result = run_cli(exe, args[0], "--database", str(db), *args[1:])
                check(result.returncode == 0, f"{args} exit {result.returncode}")
                json.loads(result.stdout)  # raises unless stdout is pure JSON

        def secret_manifest_sanitized():
            secret_run = root / "run-secret"
            write_run(secret_run, "run-secret", "2026-12-14T09:00:00.000Z",
                      [("task-a", "PASS")])
            doc = json.loads((secret_run / "run_manifest.json").read_text())
            doc["api_key"] = "FAKE_SECRET_CLI"
            doc["model"]["password"] = "FAKE_SECRET_CLI_MODEL"
            doc["agent_config"] = {
                "max_steps": 10,
                "client_secret": "FAKE_SECRET_CLI_AGENT",
                "chat_options": {"temperature": 0.0,
                                 "authorization": "FAKE_SECRET_CLI_CHAT"},
            }
            (secret_run / "run_manifest.json").write_text(json.dumps(doc))
            result = run_cli(exe, "import", str(secret_run), "--database", str(db))
            check(result.returncode == 0, f"secret run import: {result.stderr}")
            shown = run_cli(exe, "show", "run-secret", "--database", str(db),
                            "--format", "json")
            check(shown.returncode == 0, "show secret run")
            check("FAKE_SECRET_CLI" not in shown.stdout,
                  "show JSON must not leak secret values")
            parsed = json.loads(shown.stdout)
            check(parsed["manifest"]["dataset"]["dataset_id"] == "ogk-core",
                  "safe provenance kept in show output")
            check(parsed["manifest"]["agent_config"]["max_steps"] == 10,
                  "safe agent_config kept")
            out = root / "secret-dash.html"
            dash = run_cli(exe, "dashboard", "--database", str(db),
                           "--output", str(out))
            check(dash.returncode == 0, "dashboard after secret import")
            check("FAKE_SECRET_CLI" not in out.read_text(),
                  "dashboard must not leak secret values")

        for name, fn in [
            ("--help exits 0 for top level and commands", help_exit_0),
            ("import, identical re-import, list JSON, show JSON", import_list_show),
            ("trend JSON and overview JSON", trend_and_overview_json),
            ("dataset/model filters", filters),
            ("invalid arguments exit 2", invalid_args_exit_2),
            ("missing database (exit 3, not created) and unknown run (exit 2)",
             missing_database_and_run),
            ("malformed run import exits 2 and stores nothing", invalid_run_exit_2),
            ("dashboard writes once, refuses overwrite, sanitized",
             dashboard_no_overwrite_and_sanitized),
            ("JSON stdout contains only JSON", json_stdout_is_pure),
            ("manifest secrets sanitized in DB output and dashboard",
             secret_manifest_sanitized),
        ]:
            test(name, fn)

    if failures:
        print(f"SOME TESTS FAILED ({len(failures)})")
        return 1
    print("ALL TESTS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
