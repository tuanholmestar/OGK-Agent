# Phase 3 Integration, Regression, and Handover

**Date:** 2026-12-04
**Branch:** `feature/phase3-tool-foundation`
**A4.16 test commit:** `407c7f3356786691a425c571a0ea73c70ff4fc75`

The status table below records A4.16's historical validation, not A4.19.

## Status summary

| Area | Status | Evidence |
|---|---|---|
| Ubuntu 24.04 configure and build | PASS | [GitHub Actions run #38](https://github.com/tuanholmestar/OGK-Agent/actions/runs/47339246390) |
| CTest suite | PASS | 4/4 targets passed in run #38 |
| Phase 2 regression | PASS | All configured CTest targets passed; existing tests were retained |
| Windows local configure/build | NOT RUN | Not repeated after the prior CMake Tools configure failure returned no diagnostic |
| Live SearXNG integration | NOT RUN | No live endpoint was configured; WebSearchTool uses MockHttpClient tests |
| AgentLoop/Harness/Benchmark integration | NOT RUN | Explicitly outside Phase 3 scope |
| `exec` Tool implementation | NOT IMPLEMENTED (A4.16) | No ExecTool source, registration, or Tool-level tests existed at the A4.16 handover; A4.19 later deferred it under P3-D55 |
| `ToolResultSerializer` | NOT IMPLEMENTED (A4.16) | No serializer implementation, integration call site, or test existed at the A4.16 handover; implemented in A4.19 |

This table confirms the integration and regression checks run for A4.16.
A4.19 validation is tracked separately below.

## A4.17 gap resolution (historical baseline)

The findings below record the audit before the A4.19 implementation.

| Component | Actual status | Contract status | Remaining action |
|---|---|---|---|
| ToolResultSerializer | No implementation or tests were found. `ToolRegistry::execute()` returns a `ToolResult`; no serializer call site or ToolResult-to-conversation-history path exists in the current code. | P3-D20 approves the default 8 KiB limit. [Overall Design §3.8](./phase-3-overall-design.md) requires compact valid JSON and, for oversized data, an envelope with truncated status, original size, and a UTF-8-safe preview. It does not define the normal success/error JSON mapping, envelope field names/types, what bytes define “original size,” what content is previewed, or whether the envelope itself must fit within 8 KiB. | Approve the exact normal and oversized-result schemas and byte-budget rules before implementation; then add focused tests and integrate at the conversation-history boundary when that path exists. |
| NativeEnvironment process execution | Implemented on Linux. It uses `execve` with a separate argument vector, rejects executables outside its configured allowlist, and covers timeout, output limits, and process-group cleanup in [native_environment_linux_tests.cpp](../tests/native_environment_linux_tests.cpp). Windows returns `ResourceUnavailable`. | [API Contracts §3](./phase-3-api-contracts.md) identifies the NativeEnvironment process behavior (D16–D18) as Approved. The Linux capability is not an ExecTool. | No missing Linux Environment behavior was identified against that approved contract; Windows process execution remains unavailable as documented. |
| ExecTool | No implementation, registration, or Tool-level tests exist. | [Tool Specs §2](./phase-3-tool-specs.md) marks the Tool contract Proposed; `arguments.maxItems=64` is approved, but the schema details, output shape, and most error mappings remain Proposed/TBD. P3-D50 separately approves UTF-8 validation of both process output streams and `ExecutionFailed` without exposing either stream if either is invalid. | Keep ExecTool deferred until its full contract is approved. The approved P3-D50 behavior has no Tool implementation or output-validation tests yet. |
| Process output UTF-8 handling | NativeEnvironment returns stdout/stderr as byte vectors; it does not validate them as UTF-8. No invalid-UTF-8 process-output tests were found. | P3-D50 is Approved, while the Tool that would apply this behavior is Proposed. Tool Specs also leaves the proposed UTF-8 truncation-boundary behavior unresolved. | Resolve whether P3-D50 is required as part of a future ExecTool and approve its interaction with output-limit truncation before implementing that Tool. |

### Phase 3 closure recommendation

**NOT CLOSED.** The approved P3-D20 serializer limit is not implemented, and
its oversized-result envelope and byte-budget details are insufficiently
specified to implement without guessing. Separately, the approved P3-D50
process-output rule has no Tool-level implementation because ExecTool remains
Proposed. Resolve that scope relationship explicitly; do not treat the
Environment process runner as an ExecTool or promote the Proposed ExecTool
contract to Approved.

## A4.19 approved contract and implementation

### ToolResultSerializer

[`ToolResultSerializer`](../include/ogk/tools/tool_result_serializer.hpp)
exposes `serialize(const ToolResult&)` and uses a default maximum of 8,192
bytes for the entire compact JSON string returned.

- Success serializes as `success` (boolean), `data` (JSON object), and `error`
  (`null`).
- Error serializes as `success: false`, `data: null`, and `error` containing
  `code` (the stable `to_string(ErrorCode)` string), `message` (string), and
  `field_path` (string or `null` when absent).
- A normal compact serialization at or below 8,192 bytes is returned intact.
  Oversized results use a valid compact envelope with `success` (boolean),
  `truncated: true`, `original_size_bytes` (the byte length of the complete
  normal compact JSON before truncation), and `preview` (the longest
  UTF-8-valid prefix that lets the envelope itself fit within the limit).
  The normal JSON is never truncated in place.
- Invalid UTF-8, non-finite numbers, non-JSON extension values (`binary`,
  `discarded`), and JSON dump failures throw `ToolResultSerializationError`,
  a `std::runtime_error` subtype. Serialization does not return a partial
  result or convert failure to a `ToolResult`.
- Compact `nlohmann::json` serialization provides deterministic object-key
  ordering. Focused unit tests are in
  [`unit_tests.cpp`](../tests/unit_tests.cpp).

The serializer is a standalone Phase 3 component. AgentLoop/conversation
history integration remains outside Phase 3; no consumer call site currently
exists.

### ExecTool

ExecTool is **Deferred** to the execution/runtime phase under P3-D55 and is
not a Phase 3 deliverable. The approved Linux `NativeEnvironment` process
runner remains a separate capability, not an ExecTool. P3-D50 stays Approved
for a future process-output consumer; it does not require adding that consumer
in Phase 3. Other ExecTool schema, output, error-mapping, normalization, and
timeout/output-limit details remain Proposed/TBD.

### Phase 3 closure

**CLOSED for the Approved Phase 3 scope.** The implementation commit and
follow-up test fix passed the Ubuntu 24.04 CI build and all configured CTest
targets in [run #42](https://github.com/tuanholmestar/OGK-Agent/actions/runs/47347281041).
ExecTool remains Deferred under P3-D55 and is not included in this closure.

### A4.19 validation status

| Check | Status | Evidence |
|---|---|---|
| CMake configure | PASS | Completed locally before the build attempt |
| Windows local build | FAIL (no useful diagnostic) | Build stopped at unchanged `src/env/native_environment.cpp.obj`; no compiler diagnostic was emitted |
| Local focused/full unit tests | NOT RUN | Build did not complete |
| Initial A4.19 GitHub Actions | FAIL | [Run #41](https://github.com/tuanholmestar/OGK-Agent/actions/runs/47346661127) found a test compile error: nlohmann::json has no `discarded()` factory; corrected in commit `26ee6c1` |
| A4.19 GitHub Actions after fix | PASS | [Run #42](https://github.com/tuanholmestar/OGK-Agent/actions/runs/47347281041), commit `26ee6c1d2c6f270f2a9c389eac76083f7c906005`: build passed; all 4/4 CTest targets passed |

## Implemented modules

- **Tool core:** [`Tool`](../include/ogk/tools/tool.hpp) defines the common
  contract. [`ToolResult`](../include/ogk/tools/tool_result.hpp) represents
  success/error results and requires success data to be a JSON object.
- **Registry and validation:** [`ToolRegistry`](../src/tools/tool_registry.cpp)
  owns Tools with `unique_ptr`, caches validated schemas, applies
  [`ToolPolicy`](../src/tools/tool_policy.cpp), validates arguments before
  execution, and sanitizes unexpected execution exceptions. Policy and
  validation rules are covered by the unit harness.
- **Environment:** [`Environment`](../include/ogk/env/environment.hpp) is
  injected into file and vision Tools. [`FakeEnvironment`](../tests/support/fake_environment.hpp)
  is test-only. [`NativeEnvironment`](../include/ogk/env/native_environment.hpp)
  provides the platform implementation; Linux has a dedicated integration
  test target.
- **HTTP:** [`HttpClient`](../include/ogk/infrastructure/http_client.hpp) is
  the transport abstraction; [`CurlHttpClient`](../include/ogk/infrastructure/curl_http_client.hpp)
  is the production implementation and
  [`MockHttpClient`](../tests/support/mock_http_client.hpp) is test-only.
  [`OllamaClient`](../include/ogk/llm/ollama_client.hpp) integration uses the
  CI-local mock server. [`WebSearchTool`](../include/ogk/tools/web_search_tool.hpp)
  tests use MockHttpClient rather than a live SearXNG service.
- **Memory:** [`MemorySaveTool`](../include/ogk/tools/memory_tool.hpp) and
  [`MemorySearchTool`](../include/ogk/tools/memory_tool.hpp) use the
  [`MemoryStore`](../include/ogk/infrastructure/memory_store.hpp) abstraction.
  SQLiteMemoryStore is exercised with temporary databases.
- **Tools present in the build:** `calculator`, `todo_list`, `read_file`,
  `write_file`, `memory_save`, `memory_search`, `web_search`,
  `vision_analyze`, and `clarify`.
- **Skills:** [`SkillFrontMatterParser`](../include/ogk/skills/skill_front_matter_parser.hpp),
  [`SkillLoader`](../include/ogk/skills/skill_loader.hpp),
  [`SkillSelector`](../include/ogk/skills/skill_selector.hpp), and
  [`SkillInjector`](../include/ogk/skills/skill_injector.hpp) are independent
  of AgentLoop. Three default Markdown Skills are in [`skills/`](../skills/).

## Integration coverage

The A4.16 tests add the following cross-component paths:

- ToolRegistry → ToolPolicy → schema validation → ReadFileTool →
  FakeEnvironment, including invalid arguments and deny-over-allow preventing
  environment access.
- ReadFileTool → NativeEnvironment using a temporary Linux workspace.
- SkillLoader → SkillSelector → SkillInjector using temporary Skill files.

Existing tests also cover:

- Registry lookup, policy, schema validation, Tool execution, and exception
  handling in [`unit_tests.cpp`](../tests/unit_tests.cpp).
- ReadFileTool and WriteFileTool with FakeEnvironment.
- WebSearchTool with MockHttpClient.
- MemorySaveTool/MemorySearchTool through SQLiteMemoryStore in
  [`memory_store_tests.cpp`](../tests/memory_store_tests.cpp).
- OllamaClient/CurlHttpClient against the CI-local mock HTTP server in
  [`ollama_client_integration_tests.cpp`](../tests/ollama_client_integration_tests.cpp).
- NativeEnvironment file and process behavior in
  [`native_environment_linux_tests.cpp`](../tests/native_environment_linux_tests.cpp).

The CTest targets run in CI are `ogk_unit_tests`, `ogk_memory_store_tests`,
`ogk_integration_tests`, and `ogk_native_environment_linux_tests`. There is no
separate Phase 2-only target; the complete configured suite, including the
existing unit and integration tests, passed without skipping targets.

## Dependency and lifetime notes

- ToolRegistry owns registered Tools and uses one policy/schema-validation
  path for definitions and execution.
- Read/write/vision Tools hold non-owning Environment references;
  MemorySaveTool/MemorySearchTool hold non-owning MemoryStore references;
  [`ClarifyTool`](../include/ogk/tools/clarify_tool.hpp) holds a non-owning
  [`UserInteraction`](../include/ogk/tools/user_interaction.hpp) pointer. Those
  dependencies must outlive their Tools.
- WebSearchTool owns its HttpClient. OllamaClient's injected HTTP client
  ownership preserves the existing copyable client behavior.
- SkillMatch contains references to Skills; the source Skill collection must
  remain alive through injection.
- The Registry is synchronous and not thread-safe. NativeEnvironment is not a
  complete sandbox.
- A4.16 changed tests and this handover document only; it did not change
  production or Phase 2 public interfaces.

## Known limitations and unresolved decisions

The following documented limitations remain:

- NativeEnvironment is not a complete sandbox. Windows process execution is
  unavailable; the non-Linux/non-Windows fallback does not provide the same
  handle-relative file guarantee.
- JSON Schema support is limited to the approved subset.
- Skill matching does not normalize Vietnamese accents.
- SQLite LIKE is not semantic search.
- WebSearchTool depends on a configured SearXNG endpoint and its JSON output.
  Live SearXNG behavior remains NOT RUN.
- VisionAnalyzeTool depends on a model with image capability.
- ToolResultSerializer is implemented under P3-D20/P3-D53/P3-D54. Its runtime
  consumer call site remains outside Phase 3 because AgentLoop/conversation
  history is not implemented in this scope.

Do not treat Proposed/TBD details in the Design Drafts as Approved. In
particular:

- Tool Specs do not approve each Tool's complete schema, output shape, or error
  mapping. WebSearch limits, Memory search semantics, Calculator bounds,
  Vision details, and several business-error mappings remain Proposed/TBD.
- TodoList ID generation/reuse, capacity-overflow mapping, and repeated
  completion behavior remain Proposed/TBD.
- Clarify cancellation, empty-answer, selected-option/null, and timeout
  semantics remain Proposed/TBD.
- ToolRegistry duplicate-registration details and several API-contract
  exception/lifecycle behaviors remain Proposed/TBD.
- MemoryStore API details such as empty-query behavior, transaction/storage
  mappings, and migration remain Proposed/TBD.

## Not implemented in this scope

- ExecTool is Deferred beyond Phase 3 by P3-D55. It has no source,
  registration, or Tool-level tests by design. The separate Linux
  [`NativeEnvironment`](../include/ogk/env/native_environment.hpp) process
  runner is implemented and tested; P3-D50 remains for a future Tool that
  consumes process output.
- ToolResultSerializer is implemented and covered by focused unit tests.
  AgentLoop/conversation-history integration is outside Phase 3 and has no
  current consumer call site.
- AgentLoop, Harness, SandboxEnvironment, and Benchmark remain outside the
  Phase 3 scope.

Phase 3 is **CLOSED for the Approved scoped deliverables**, based on A4.19
Ubuntu 24.04 CI run #42. ExecTool remains Deferred and P3-D50 remains approved
for a future process-output consumer; neither is represented as implemented
in Phase 3.
