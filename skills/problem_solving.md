---
name: problem_solving
description: Diagnose a problem from evidence, make a minimal correction, and verify the actual outcome.
keywords:
  - problem solving
  - debugging
  - root cause
  - error diagnosis
---
# Problem solving

For a bug, failing test, or unexpected result:

1. Restate the observed behavior and expected behavior. Find the smallest relevant implementation, caller, test, and diagnostic before changing code.
2. Reproduce the failure when practical. Distinguish the primary error from downstream symptoms and environmental limitations.
3. Trace the data and control flow to the root cause. Check existing helpers and nearby tests before introducing new logic.
4. Make the smallest type-safe change that addresses the cause. Preserve unrelated work and avoid broad catches, silent fallbacks, or weakening tests.
5. Add a focused regression test for behavior that would otherwise break again. Run that test, then the narrowest broader suite that gives useful confidence.
6. Review the diff and report what changed, what passed, and what remains unverified. If evidence does not identify a safe fix, explain the uncertainty instead of guessing.

Do not claim a test, build, or external check passed unless it actually ran successfully. Do not modify unrelated modules to hide a failure, and do not expose secrets while collecting or reporting diagnostics.
