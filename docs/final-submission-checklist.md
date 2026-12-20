# Final Submission Checklist — OGK-Agent

Branch: `feature/wp7.5-7.7-completion`
Deadline: 10/01/2027 (internal freeze 03/01/2027).

Legend: [ ] = to verify/complete, ✅ = evidenced done, BLOCKED = cannot verify here.

## Mandatory (per assignment)

- [x] WP7.5: second LLMClient implementation (StrataClient) over the frozen
      `LLMClient` interface; OllamaClient intact. (code + mock tests)
- [x] WP7.5: request/response/tool/usage mapping + error mapping; mock-verified.
- [x] WP7.5: no API key hardcoded/committed/logged; env-only.
- [x] WP7.6: `Blocked` status distinct from PASS/FAIL/ERROR; never PASS.
- [x] WP7.6: `tool_called`/`tool_succeeded` via trajectory; missing trajectory ->
      Error (not PASS); called-but-failed -> Fail.
- [x] WP7.6: dataset 11 tasks preserved (5 Easy/4 Medium/2 Hard); three tasks
      upgraded to functional tool-verified checks (dataset 1.1.0).
- [x] WP7.7: four Mermaid diagrams matching source.
- [x] WP7.7: architecture/README/technical report/handover/QA report updated.
- [x] C++23 full build succeeds (BUILD_EXIT=0); C++26 isolated target intact.
- [x] Public Approved API not broken (WP7.6 additions backwards-compatible).
- [x] WP7.9: MSYS2 CI root-cause fixed (Windows/POSIX path mismatch in Python
      wrappers); script paths converted to MSYS2 form, exe path normalized in
      wrappers; full build BUILD_EXIT=0; conversion verified cross-platform
      (MSYS2/Ubuntu/MSVC). Commit `b58fde9`.
- [x] WP7.9: MSYS2 CI root-cause fixed (Windows/POSIX path mismatch in Python
      wrappers); script paths converted to MSYS2 form (POSIX python OR MSYSTEM),
      exe path normalized in wrappers; full build BUILD_EXIT=0; conversion
      verified cross-platform. Commits `b58fde9`, `6447a56`.
- [x] **Cross-platform CI green on last CI-verified commit (`cb8b0f3`)** — Run ID
      50600193508
      (https://github.com/tuanholmestar/OGK-Agent/actions/runs/50600193508) SUCCESS:
      Windows MSYS2 UCRT64 + GCC: PASS (CTest suite PASS)
      Ubuntu 24.04: PASS (CTest suite PASS)
      Windows MSVC + vcpkg: PASS
      C++26 P2741R3 (Clang 18): PASS
      Verified via GitHub Actions API: conclusion=success, all 4 jobs completed.
      Parent commit `6447a56` (run 50473418790) was also all-success.
Code commit `c6df43c` green (run 50618226994); this documentation commit is
      the branch tip (round-2 fixes `103727a` probe status/redaction,
      `570377b` agent-loop batch fixture+tests, `735aae8` MSVC mock-server
      ensure, plus `c6df43c` docs). CI Run ID 50618226994 on `c6df43c` is
      SUCCESS
      (https://github.com/tuanholmestar/OGK-Agent/actions/runs/50618226994) —
      all 4 jobs, including the previously failing runtime-config probe tests,
      oversized-batch test, and MSVC mock-server probe connectivity. Older
      failing runs 50614739571 (166) and 50614676964 (165) are superseded.
      Round-2 failure groups fixed: probe http_status-on-success + secret
      redaction at source (with 4 regression tests), oversized-batch fixture
      corrected + boundary tests, and MSVC mock server made step-robust via
      ensure_mock_server.ps1.
- [ ] **Live Cerebras real-model verification** — requires credential + verified
      endpoint/model. BLOCKED/NOT RUN here.
- [x] Full CTest pass in CI (Run ID 50473418790, commit `6447a56`) — CTest suite
      step succeeded on Windows MSYS2 UCRT64 + GCC and Ubuntu 24.04 jobs.
      Some local executions blocked by host AppControl 4551. CI authoritative.

## Suggested

- [ ] Live Cerebras smoke test via `ogk_real_cerebras_tests` (opt-in) with real key.
- [ ] Run full `ctest` in CI and record green status/link.
- [ ] Confirm dataset difficulty distribution against the original assignment doc
      (dataset v1.2.0 is 12 tasks at 6 Easy/4 Medium/2 Hard, clearing the 4/4/2
      minimum; the 5/4/2 note predates the `time-utc` addition).

## Optional

- [ ] First-class Kaggle/Strata adapter (not added; YAGNI; documented as future).
- [ ] Streaming support (not added; documented limitation).

## Evidence / how to verify

- Build: `cmake --build build-win` -> BUILD_EXIT=0.
- Strata mock: `python tests/run_integration_tests.py ./build-win/ogk_strata_integration_tests.exe`
  (9–11 assertions; no credentials).
- WP7.6: `ctest -R ogk_harness_tests` (fixed assertion; see git log).
- Live Cerebras: build with `-DOGK_BUILD_REAL_CEREBRAS_TESTS=ON`, set
  `OGK_REAL_CEREBRAS=1` + key/base/model, `ctest -R ogk_real_cerebras_tests`.
- CI: push branch, check GitHub Actions runs on the commit SHA.

## Submission notes

- Do not merge `main` into this branch for submission unless the instructor/task
  explicitly requires it; the branch is a clean linear extension of the
  WP7.1–WP7.4 base.
- If the instructor requires a green CI badge, merge/reenable CI on this branch
  and paste the run link/SHA after it succeeds.
- Clearly report live Cerebras and local AppControl-blocked executions as
  BLOCKED/NOT RUN; do not present mock results as live.