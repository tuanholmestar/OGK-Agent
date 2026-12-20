# Contributing

Thanks for improving OGK-Agent. This project is a C++23 AI-agent framework
with an independent C++26 verification target. Keep changes focused, tested,
and compatible with the approved architecture.

## Workflow and branches

- Do not work directly on `main`/`master`. Create a feature branch from the
  current integration branch, for example
  `feature/<short-description>`.
- Do not force-push shared branches. Do not merge into `main`/`master` without
  explicit maintainer approval.
- Preserve existing user changes. If the working tree has uncommitted work,
  inspect it before editing; do not reset, checkout, or discard it.
- Keep commits focused and reviewable. Use conventional-style messages such as
  `feat(tools): ...`, `fix(harness): ...`, `test(agent): ...`,
  `docs: ...`, `ci: ...`.
- Avoid giant commits that mix refactors, behavior changes, and documentation.
  Split when the split improves review or rollback.

## Coding style and design

- C++23 for framework code; C++20/17 features only where they add value and
  the compiler/standard library supports them. The independent C++26 target
  must remain isolated (P2741R3) and must not change the framework standard.
- Follow the existing file/module layout: public headers under `include/ogk/...`,
  implementation under `src/...`, tests under `tests/...`.
- Use RAII, smart pointers for ownership, `std::optional`/`std::variant` where
  they model the domain, and clear error codes/results. Avoid broad catch/
  silent fallbacks.
- Keep dependencies minimal and pinned or fetched with a verified tag. Do not
  add a duplicate library for existing functionality.
- Do not add abstractions/classes/tests only to satisfy a count. Prefer
  behavior-preserving refactors with tests and a clear reason.
- Preserve public APIs when possible. If a public API must change, document it
  and add an ADR/backward-compatibility note.
- Keep tool execution safe: argv-based execution, policy checks, timeouts,
  output limits, workspace confinement, and no secrets in arguments/logs.
  Exec is not a complete sandbox; document platform limits.
- Comments should explain non-obvious constraints/security boundaries, not
  restate code. Do not add noisy comments.

## Build and test before committing

From a clean build directory:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DBUILD_TESTING=ON -DOGK_BUILD_EXAMPLES=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Also verify the change relevant to your area, e.g.:

- C++26 target (when touching the C++26 test/feature):
  `cmake -S . -B build-cpp26 -DCMAKE_CXX_COMPILER=clang++-18 ...`
  with `OGK_BUILD_CPP26_TEST=ON` and `OGK_REQUIRE_CPP26_TEST=ON`.
- Live provider tests are opt-in and never required for CI. Do not commit
  credentials. If a live test cannot run, report it as BLOCKED/NOT RUN with
  the reason; do not substitute mock results for live results.

On Windows hosts with Application Control, executing freshly built unsigned
binaries may fail with `WinError 4551`. Verify the build and rely on CI for
test execution; note the environmental block rather than weakening tests.

## Tests and evidence

- Add or update unit/integration tests for behavior changes. Mock-based tests
  must not require Kaggle or a real model.
- Do not create fake tests or tests that only check "does not crash" without
  asserting behavior.
- Report actual commands/results. Do not mark PASS without evidence. Distinguish
  local build/test, CI, mock, and live results.
- Update `docs/development/IMPLEMENTATION_STATUS.md` and, for material changes,
  the relevant design/handover/QA report. Keep claims consistent with observed
  results.

## Documentation

- Update README and the relevant `docs/` page when behavior, configuration,
  tools, skills, benchmarks, or build steps change.
- Never commit API keys, tokens, or real user data. Use environment variable
  names and placeholders in examples.
- Keep diagrams/ADR consistent with implementation. A Design Draft is not an
  approved decision; record new decisions as ADRs.

## Pull request checklist

- [ ] Branch is based on the current integration branch; no unintended merges.
- [ ] Build passes on the relevant platform(s) (Ubuntu/GCC, Windows MSYS2/GCC,
      Windows MSVC/vcpkg as applicable).
- [ ] Relevant unit/integration tests pass in CI; no skipped/fake tests.
- [ ] C++ standard/feature claims are backed by code/CI evidence.
- [ ] Public API changes are documented and compatibility is assessed.
- [ ] Security-sensitive changes include a threat/limitation note.
- [ ] No secrets, build artifacts, binaries, logs, or temporary files are
      committed.
- [ ] README/docs/CHANGELOG updated when user-facing behavior changes.
- [ ] `git diff --check` is clean; no whitespace/conflict errors.
- [ ] Live integration status is accurate (PASS only if actually run; otherwise
      BLOCKED/NOT RUN with reason).

## Security

Follow `docs/SECURITY.md`. Do not weaken path confinement, policy defaults,
timeout/output limits, or secret handling without an ADR and review. Report
issues privately and never include live credentials in a report or commit.