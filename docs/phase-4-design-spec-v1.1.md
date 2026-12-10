# Phase 4 – Agent Core & Loop Detection
## Design Specification v1.1

| Metadata | Value |
|---|---|
| Project | FRIDAY – AI Agent with Ollama API |
| Phase | Phase 4 – Agent Core & Loop Detection |
| Document | Design Specification |
| Version | 1.1 |
| Status | **APPROVED** |
| Language | C++23 |
| Architecture | Architecture v1.0 |
| Last Updated | 2026-12-08 |

---

# 1. Overview

## 1.1. Purpose

Phase 4 implements the Agent Core and Agent Loop for FRIDAY.

The main responsibilities are:

- Manage conversation history.
- Coordinate LLM interactions.
- Process native Tool Calling responses.
- Execute tools through the existing ToolRegistry.
- Detect repetitive and alternating tool-call patterns.
- Enforce execution limits.
- Provide lifecycle events through an Observer interface.
- Terminate Agent execution gracefully.

Phase 4 must reuse the existing Phase 2 and Phase 3 interfaces wherever possible.

## 1.2. Scope

Phase 4 consists of the following Work Packages:

| Work Package | Description |
|---|---|
| WP4.1 | Dependency Audit & Contract Review |
| WP4.2 | Conversation History |
| WP4.3 | AgentLoop Core |
| WP4.4 | Tool Calling Integration |
| WP4.5 | LoopDetector |
| WP4.6 | Max Steps & Graceful Termination |
| WP4.7 | Step Hook / Observer |

## 1.3. Out of Scope

The following features are not included in Phase 4:

- ExecTool implementation.
- Operating system command execution.
- Full execution sandbox.
- GUI.
- Web interface.
- Persistent conversation storage.
- Automatic LLM retry.
- Context pruning or automatic summarization.
- Run timeout and cancellation token.
- Harness implementation.

---

# 2. Architecture Principles

## 2.1. Existing API Reuse

Phase 4 must reuse the existing public interfaces.

The following interfaces must not be changed without separate approval:

- Phase 2 LLM interfaces.
- Phase 3 Tool interfaces.
- ToolRegistry.
- ToolPolicy.
- ToolResult.
- ToolResultSerializer.
- Skill Loader, Selector and Injector.

Only the three approved Phase 2 corrective changes described in Section 3 are allowed.

## 2.2. Dependency Direction

AgentLoop coordinates existing components but does not own their lifetimes.

The Composition Root owns:

- LLMClient / OllamaClient.
- ToolRegistry.
- Registered Tools.
- Skill collection.

AgentLoop receives non-owning references to its dependencies.

ToolRegistry owns registered Tools through `std::unique_ptr<Tool>`.

If a Tool depends on an Environment object through a non-owning reference, the Environment must outlive that Tool.

## 2.3. Dependency Overview

```text
Composition Root
    |
    +-- LLMClient
    |
    +-- ToolRegistry
    |       |
    |       +-- ToolPolicy
    |       +-- Tool instances
    |
    +-- Skill collection
    |
    +-- AgentLoop
            |
            +-- LLMClient
            +-- ToolRegistry
            +-- ToolResultSerializer
            +-- SkillLoader
            +-- SkillSelector
            +-- SkillInjector
            +-- LoopDetector
            +-- AgentObserver(s)
```

AgentLoop must not depend on HarnessRunner.

LoopDetector must remain independent of AgentLoop.

---

# 3. Approved Corrective Changes

Three corrective changes to Phase 2 have been approved.

These changes must be completed before Tool Calling Integration.

## P2-C01 – Tool Message Serialization

Correct the Tool Message serialization key.

Current implementation:

```json
{
    "role": "tool",
    "name": "example_tool",
    "content": "..."
}
```

Expected implementation:

```json
{
    "role": "tool",
    "tool_name": "example_tool",
    "content": "..."
}
```

The serializer must use `tool_name` instead of `name`.

## P2-C02 – Tool Arguments Parsing

The parser must support both formats:

JSON object:

```json
{
    "arguments": {
        "query": "example"
    }
}
```

String containing a JSON object:

```json
{
    "arguments": "{\"query\":\"example\"}"
}
```

Both formats must result in a valid JSON object.

Invalid JSON and unsupported argument types must be handled safely.

## P2-C03 – Tool Call ID Preservation

Preserve ToolCall ID when available.

The ID must be carried from the LLM response to the corresponding Tool Message.

Expected mapping:

```text
Assistant ToolCall
        |
        v
ToolCall.id
        |
        v
Tool Execution
        |
        v
Tool Message.tool_call_id
```

ToolCall ID is optional. Missing IDs must not automatically invalidate an otherwise valid Tool Call.

## 3.1. Regression Requirements

After implementing P2-C01, P2-C02 and P2-C03:

- Add unit tests for all three changes.
- Run existing Phase 2 tests.
- Run existing Phase 3 tests.
- Verify that no existing public interface has been unintentionally changed.

---

# 4. Conversation History

## 4.1. Data Structure

Conversation history uses:

```cpp
using ConversationHistory = std::vector<ogk::llm::Message>;
```

No additional ConversationHistoryManager class is required in the MVP.

## 4.2. History Ownership

Each Agent run owns its own conversation history.

History is initialized at the beginning of a run and returned as part of AgentRunResult.

The history is not persisted between separate runs in Phase 4.

## 4.3. Message Flow

The expected message sequence is:

```text
System Message
      |
      v
User Message
      |
      v
Assistant Message
      |
      +---- No Tool Calls ----> Final Response
      |
      +---- Tool Calls
                |
                v
           Tool Message(s)
                |
                v
           Assistant Message
```

## 4.4. Tool Message Construction

For each Tool Call, AgentLoop creates exactly one corresponding Tool Message.

The Tool Message must contain:

- `role = MessageRole::Tool`
- Serialized ToolResult in its content.
- `tool_name = ToolCall.name`
- `tool_call_id = ToolCall.id` when available.

Tool results must be serialized using the existing ToolResultSerializer.

AgentLoop must not implement another ToolResult serializer.

---

# 5. AgentLoop Core

## 5.1. Design Pattern

AgentLoop uses the Template Method pattern.

The public `run()` method controls the execution lifecycle.

The `run()` and `act()` methods are non-virtual.

Extension points are:

```cpp
build_request()
think()
execute_tool_call()
```

These extension points may be overridden according to the implementation design.

Subclasses must not bypass the execution invariants controlled by `run()`.

## 5.2. Responsibilities

AgentLoop is responsible for:

1. Initialize a run.
2. Construct the LLM request.
3. Send the request to the LLM.
4. Validate the response.
5. Append the Assistant Message to history.
6. Check execution limits.
7. Preflight Tool Calls.
8. Execute Tool Calls sequentially.
9. Serialize Tool Results.
10. Append Tool Messages to history.
11. Notify registered observers.
12. Return AgentRunResult.

## 5.3. Native Tool Calling

AgentLoop must use the native Tool Calling protocol.

The flow is:

```text
AgentLoop
    |
    v
LLMClient::chat()
    |
    v
ChatResponse
    |
    v
response.message.tool_calls
    |
    v
ToolRegistry::execute()
    |
    v
ToolResult
    |
    v
ToolResultSerializer::serialize()
    |
    v
Tool Message
    |
    v
Conversation History
```

Do not implement a second JSON parser, regex parser or text-based Tool Call parser inside AgentLoop.

## 5.4. ToolDefinition Mapping

There are two different types:

- `ogk::tools::ToolDefinition`
- `ogk::llm::ToolDefinition`

They must not be treated as the same type.

AgentLoop maps the definitions at its boundary.

Use one helper function:

```cpp
to_llm_tool_definitions()
```

The mapping is performed only by the default `build_request()` implementation.

## 5.5. Tool Execution

The default `execute_tool_call()` must call:

```cpp
ToolRegistry::execute()
```

ToolRegistry remains responsible for:

- Tool lookup.
- Policy validation.
- Schema validation.
- Tool execution.

An overridden `execute_tool_call()` must wrap or extend the Registry execution flow, not bypass it.

---

# 6. RunContext and AgentRunResult

## 6.1. RunContext

RunContext stores mutable state during one Agent run.

Proposed structure:

```cpp
struct RunContext {
    AgentRunRequest request;
    ConversationHistory history;
    ogk::llm::Message system_message;

    std::size_t llm_calls = 0;
    std::size_t tool_calls = 0;

    bool context_warning_emitted = false;
};
```

The RunContext type is available to the relevant AgentLoop implementation and extension points.

## 6.2. AgentRunResult

AgentRunResult contains:

- Complete conversation history.
- Termination reason.
- Final response.
- Number of LLM calls.
- Number of Tool Calls.
- Diagnostics.

Do not add a separate `success` boolean.

The result's success status must be inferred from its termination reason.

---

# 7. Tool Calling Integration

## 7.1. Multiple Tool Calls

When the LLM returns multiple Tool Calls in one Assistant Message:

- Execute them sequentially.
- Preserve the model-provided order.
- Create one Tool Message per Tool Call.
- Preserve each Tool Call ID when available.

Example:

```text
Assistant:
    ToolCall A
    ToolCall B
    ToolCall C

Execution:
    A -> Tool Message A
    B -> Tool Message B
    C -> Tool Message C
```

Parallel execution is not included in the MVP.

## 7.2. Tool Execution Errors

ToolRegistry normally returns a ToolResult, including when a Tool fails.

Such errors must be serialized and returned to the LLM through a Tool Message.

An ordinary ToolResult error does not automatically terminate the Agent.

If a Tool returns an error in the middle of a batch, later Tool Calls may still execute if the batch has passed preflight.

If an unexpected exception escapes `execute_tool_call()`, the Agent terminates with `ToolExecutionError`.

## 7.3. Unknown or Blocked Tools

Unknown or policy-blocked Tool Calls must be handled through ToolRegistry.

The returned error ToolResult must be serialized and appended to history.

Repeated blocked Tool Calls are still subject to LoopDetector.

---

# 8. LoopDetector

## 8.1. Design

LoopDetector is an independent component.

It must not depend on AgentLoop.

AgentLoop owns and uses a LoopDetector instance configured for each run.

LoopDetector is reset at the beginning of every run.

## 8.2. Fingerprint

The MVP fingerprint consists of:

```text
Tool Name + Canonical JSON Arguments
```

Canonicalization uses:

```cpp
nlohmann::json::dump()
```

The default ordered JSON object representation is used.

Known limitation:

- `1` and `1.0` remain different fingerprints.
- Tool Result is not included in the fingerprint.

## 8.3. Generic Repeat Detection

Generic Repeat detects repeated identical Tool Calls.

Default thresholds:

| Occurrence | Severity |
|---|---|
| 1 | None |
| 2 | None |
| 3 | Warning |
| 4 | Warning |
| 5 | Critical |

A Critical occurrence blocks the Tool Call batch.

A warning event is emitted only when severity changes from None to Warning.

Repeated Warning states do not generate duplicate warning events.

## 8.4. Ping-Pong Detection

Ping-Pong detects alternating Tool Calls.

Example:

```text
A, B
```

No warning.

```text
A, B, A, B
```

Warning at two cycles.

```text
A, B, A, B, A, B
```

Critical at three cycles.

The sequence:

```text
A, A, A, A
```

is Generic Repeat, not Ping-Pong.

Default thresholds:

| Pattern | Severity |
|---|---|
| 2 cycles | Warning |
| 3 cycles | Critical |

## 8.5. Observe Interface

The observation operation returns the current severity.

Conceptually:

```cpp
LoopSeverity observe(const ToolCall& call);
```

The exact declaration must follow the existing project naming and type conventions during implementation.

Possible severity values:

```cpp
enum class LoopSeverity {
    None,
    Warning,
    Critical
};
```

## 8.6. LoopDetector Configuration

Proposed defaults:

```cpp
struct LoopDetectorConfig {
    std::size_t generic_warning_threshold = 3;
    std::size_t generic_critical_threshold = 5;

    std::size_t ping_pong_warning_cycles = 2;
    std::size_t ping_pong_critical_cycles = 3;
};
```

Warning threshold must be lower than Critical threshold.

---

# 9. Tool Batch Preflight

## 9.1. Purpose

All Tool Calls in one Assistant response must pass preflight before any Tool executes.

This prevents partial execution when a later Tool Call in the same batch would trigger a Critical loop.

## 9.2. Preflight Order

The required sequence is:

```text
Receive LLM response
        |
        v
Validate response
        |
        v
Append Assistant Message
        |
        v
Check Max Steps
        |
        v
Check Max Tool Calls
        |
        v
LoopDetector preflight
        |
        +---- Critical detected
        |          |
        |          v
        |     Reject entire batch
        |
        +---- No Critical
                   |
                   v
          Execute sequentially
```

## 9.3. Tool Budget Check

Check the entire batch against the remaining Tool Call budget first.

If the batch exceeds the remaining budget:

- Reject the entire batch.
- Do not execute any Tool.
- Do not update LoopDetector.
- Terminate with `MaxToolCallsReached`.

## 9.4. Critical Loop Detection

If any Tool Call in the batch produces Critical severity:

- Reject the entire batch.
- Do not execute any Tool in that batch.
- Keep the Assistant Message in history.
- Do not append Tool Messages for the rejected batch.
- `tool_calls` remains unchanged for that batch.
- Terminate with `LoopDetected`.

LoopDetector state does not need rollback because the run terminates immediately and the detector is reset before the next run.

## 9.5. Warning Events

Warning events may be emitted during preflight.

If a later Tool Call in the same batch produces Critical severity, the event sequence may be:

```text
LlmResponseReceived
LoopWarning
RunTerminated
```

There must be no `ToolExecutionStarted` event for a rejected batch.

---

# 10. Max Steps and Graceful Termination

## 10.1. AgentConfig

Proposed default configuration:

```cpp
struct AgentConfig {
    std::size_t max_steps = 10;
    std::size_t max_tool_calls = 20;

    LoopDetectorConfig loop_config{};

    ogk::llm::ChatOptions chat_options{};

    double context_warning_ratio = 0.8;
};
```

Configuration validation:

- `max_steps >= 1`
- `context_warning_ratio` must be in `(0, 1]`.
- Warning thresholds must be lower than Critical thresholds.
- `max_tool_calls` is unsigned, so zero is valid.

## 10.2. Max Steps Semantics

`max_steps` counts LLM calls.

The Nth LLM call is allowed.

If the Nth response contains Tool Calls:

- Append the Assistant Message.
- Do not execute its Tool Calls.
- Terminate with `MaxStepsReached`.

Example:

```text
max_steps = 1

LLM call #1
    |
    +---- Direct answer -> Completed
    |
    +---- Tool Calls -> MaxStepsReached
```

With `max_steps = 10`, at most nine LLM responses can open Tool Call batches.

## 10.3. Max Tool Calls Semantics

`max_tool_calls` counts individual Tool executions, not batches.

The Tool Call budget is independent of the LLM call budget.

## 10.4. Termination Reasons

The following termination reasons are defined:

```cpp
enum class TerminationReason {
    Completed,
    MaxStepsReached,
    MaxToolCallsReached,
    LoopDetected,
    LLMError,
    RequestBuildError,
    InvalidLLMResponse,
    ResponseTruncated,
    ToolExecutionError,
    SerializationError
};
```

The final implementation must use consistent naming with project conventions.

## 10.5. Response Validation

Only Assistant role responses are accepted.

| Response | Behavior |
|---|---|
| `finish_reason = stop`, normal content | Completed if no Tool Calls |
| `stop`, empty content, no Tool Calls | Completed with diagnostic |
| `stop`, contains Tool Calls | Process Tool Calls |
| `finish_reason = length` | ResponseTruncated |
| Missing finish_reason | InvalidLLMResponse |
| Empty finish_reason | InvalidLLMResponse |
| Unsupported finish_reason | InvalidLLMResponse |
| Non-Assistant role | InvalidLLMResponse |

A truncated response must not execute Tool Calls.

## 10.6. No Automatic Retry

The MVP does not retry failed LLM requests.

Errors terminate the current run according to the termination mapping.

---

# 11. Exception Handling

## 11.1. Exception Mapping

| Location | Exception | Termination Reason |
|---|---|---|
| `build_request()` | Ordinary exception | RequestBuildError |
| `think()` | InvalidRequestError | RequestBuildError |
| `think()` | Other ordinary exception | LLMError |
| `execute_tool_call()` | Ordinary exception | ToolExecutionError |
| ToolResultSerializer | Serialization exception | SerializationError |

`std::bad_alloc` must not be swallowed by general exception handling.

## 11.2. Counter Semantics

`llm_calls` increments immediately before calling `think()`.

Therefore:

- If `build_request()` fails, `llm_calls = 0`.
- If `think()` throws, the attempted LLM call is counted.

`tool_calls` increments immediately before calling `execute_tool_call()`.

Therefore:

- If the execution extension throws, the attempted Tool execution is counted.
- Tool Calls rejected during preflight are not counted as executions.

## 11.3. ToolConfigError

ToolConfigError must be handled by the Composition Root.

The default `execute_tool_call()` must not throw ToolConfigError.

---

# 12. Skill Integration

## 12.1. Ownership

The Composition Root loads the Skill collection.

The Skill collection must remain alive and immutable while AgentLoop uses it.

SkillLoader can be injected.

LoadReport is local to the loading operation.

SkillSelector and SkillInjector may be stored as value members if appropriate.

## 12.2. Per-run Selection

For each Agent run:

1. Select relevant Skills.
2. Inject selected Skills into the System Message.
3. Send the System Message with the LLM request.

## 12.3. Injection Format

The original System Prompt and injected Skills are combined into one System Message.

Skills are appended after the original System Prompt.

If no Skill matches:

- Do not add an extra blank line.
- Do not create an unnecessary empty injection block.

## 12.4. Lifetime Constraint

SkillMatch contains `std::reference_wrapper<const Skill>`.

Therefore, the referenced Skill objects must outlive all SkillMatch objects using them.

The Skill collection must not be modified while those references are in use.

---

# 13. Observer / Step Hook

## 13.1. Purpose

The Observer interface provides lifecycle events for future Phase 5 Harness integration.

AgentLoop must not depend on Harness.

## 13.2. Multiple Observers

AgentLoop supports multiple registered observers.

Observers are notified:

- Synchronously.
- On the same thread.
- In registration order.

Observers may only be registered when no run is active.

## 13.3. Event Types

```cpp
enum class AgentEventType {
    LlmResponseReceived,
    ToolExecutionStarted,
    ToolExecutionCompleted,
    LoopWarning,
    RunTerminated
};
```

## 13.4. AgentEvent Data

AgentEvent should provide the information needed by future trajectory collection.

Proposed fields include:

- Event type.
- Step index.
- Tool Call index when applicable.
- Assistant visible content.
- Optional ToolCall.
- Optional serialized ToolResult.
- Latency.
- Token usage.
- Termination reason when applicable.

The existing ChatResponse has no `thinking` field.

Do not fabricate or expose hidden reasoning traces.

## 13.5. Event Ordering

Normal execution:

```text
LlmResponseReceived
ToolExecutionStarted
ToolExecutionCompleted
ToolExecutionStarted
ToolExecutionCompleted
RunTerminated
```

For a rejected batch:

```text
LlmResponseReceived
LoopWarning (optional)
RunTerminated
```

No Tool execution events are emitted for a batch rejected during preflight.

## 13.6. Observer Exception Policy

Observer exceptions must not interrupt Agent execution.

When an observer throws an ordinary exception:

- Catch the exception.
- Record a diagnostic.
- Continue notifying other observers.
- Continue the Agent run.

Harness can detect incomplete trajectory data through diagnostics.

## 13.7. Reentrancy Protection

AgentLoop maintains a `running_` flag.

The following operations are invalid during an active run:

- Calling `run()` again.
- Calling `add_observer()`.

These operations throw `std::logic_error`.

If triggered from an Observer callback, the exception is caught by Observer notification handling and recorded as a diagnostic.

## 13.8. Thread Safety

AgentLoop is not thread-safe in the MVP.

No concurrent runs on the same AgentLoop instance are supported.

---

# 14. Context Warning

Context warning is diagnostic-only.

The warning is evaluated when:

- `chat_options.num_ctx` is configured.
- `Usage.input_tokens` is available.

The condition is:

```text
input_tokens >= num_ctx * context_warning_ratio
```

Default ratio:

```cpp
context_warning_ratio = 0.8;
```

The warning is emitted at most once per run.

If `num_ctx` is not configured, skip the context warning.

No automatic context pruning is implemented in Phase 4.

---

# 15. Security Considerations

- No ExecTool in Phase 4.
- No operating system command execution.
- No claim that NativeEnvironment is a sandbox.
- ToolPolicy and schema validation remain the responsibility of ToolRegistry.
- AgentLoop must not bypass ToolRegistry.
- AgentLoop must not log raw ToolResult payloads.
- Harness is responsible for filtering and redacting sensitive information before persistence.

---

# 16. Testing Strategy

All new behavior must have unit tests.

AgentLoop must be tested with mock dependencies before integration with the real Ollama service.

## 16.1. LoopDetector Tests

| ID | Test |
|---|---|
| LD-01 | First occurrence returns None |
| LD-02 | Second occurrence returns None |
| LD-03 | Third occurrence returns Warning |
| LD-04 | Fourth occurrence remains Warning without another warning event |
| LD-05 | Fifth occurrence returns Critical |
| LD-06 | ABAB reaches Warning |
| LD-07 | ABABAB reaches Critical |
| LD-08 | AAAA is Generic Repeat, not Ping-Pong |
| LD-09 | Detector reset clears previous state |

## 16.2. AgentLoop Tests

| ID | Test |
|---|---|
| AL-01 | Direct LLM response completes successfully |
| AL-02 | One Tool Call executes successfully |
| AL-03 | Multiple Tool Calls execute sequentially |
| AL-04 | Tool Message is appended for each Tool Call |
| AL-05 | Tool Call ID is preserved |
| AL-06 | ToolResultSerializer is used |
| AL-07 | Unknown Tool returns serialized error |
| AL-08 | Policy-blocked Tool returns serialized error |
| AL-09 | Repeated blocked Tool Call is detected |
| AL-10 | Critical in A,B,C rejects the entire batch |
| AL-11 | No Tool executes when batch is rejected |
| AL-12 | Tool budget rejection does not update LoopDetector |
| AL-13 | Tool Calls execute in model-provided order |
| AL-14 | Rejected batch history contains only the Assistant Message |

## 16.3. Response Validation Tests

| ID | Test |
|---|---|
| RV-01 | Valid Assistant response |
| RV-02 | Empty content with stop completes with diagnostic |
| RV-03 | Response with Tool Calls |
| RV-04 | Non-Assistant response is invalid |
| RV-05 | Invalid response structure |
| RV-06 | Valid finish_reason |
| RV-07 | Truncated response |
| RV-08 | Missing finish_reason |
| RV-09 | Empty finish_reason |
| RV-10 | Unsupported finish_reason |

## 16.4. Budget Tests

| ID | Test |
|---|---|
| BT-01 | Max steps permits the Nth LLM call |
| BT-02 | Tool Calls from the Nth response are not executed |
| BT-03 | max_tool_calls = 0 permits a direct answer |
| BT-04 | max_tool_calls = 0 rejects a Tool Call batch |
| BT-05 | Tool budget counts individual executions |
| BT-06 | Batch exceeding remaining budget is rejected entirely |

## 16.5. Observer Tests

| ID | Test |
|---|---|
| OB-01 | Observer receives LLM response event |
| OB-02 | Observer receives Tool execution events |
| OB-03 | Multiple observers receive events in registration order |
| OB-04 | Observer reentrant run throws and is recorded |
| OB-05 | Observer registration during run throws and is recorded |
| OB-06 | Observer exception does not interrupt Agent execution |
| OB-07 | Event ordering is correct |
| OB-08 | Rejected batch emits no Tool execution events |
| OB-09 | Observer failure does not prevent other observers from being notified |

## 16.6. Exception Tests

| ID | Test |
|---|---|
| EX-01 | `think()` exception maps to LLMError and llm_calls = 1 |
| EX-02 | `build_request()` exception maps to RequestBuildError and llm_calls = 0 |
| EX-03 | `execute_tool_call()` exception maps to ToolExecutionError and tool_calls = 1 |
| EX-04 | Serialization exception maps to SerializationError |
| EX-05 | Observer exceptions are recorded without terminating the run |

## 16.7. Skill Tests

| ID | Test |
|---|---|
| SK-01 | Matching Skill is selected |
| SK-02 | Selected Skills are injected |
| SK-03 | Original System Prompt is preserved |
| SK-04 | No matching Skills adds no unnecessary blank lines |
| SK-05 | Skill references remain valid during use |

## 16.8. Additional Required Tests

- ToolResult error in the middle of a batch does not prevent later Tool Calls from executing.
- Repeated policy-blocked Tool Calls are detected.
- Context warning is skipped when `num_ctx` is not configured.
- Context warning is emitted at most once per run.
- AgentLoop resets LoopDetector between runs.
- Run history is independent between separate runs.

---

# 17. Implementation Order

The implementation must follow this sequence:

| Order | Work | Expected Result |
|---|---|---|
| 1 | P2-C01, P2-C02, P2-C03 | Phase 2 corrective changes |
| 2 | Regression testing | Phase 2 and Phase 3 remain stable |
| 3 | WP4.2 | Conversation History |
| 4 | WP4.3 | AgentLoop Core |
| 5 | WP4.5 | LoopDetector |
| 6 | WP4.4 | Tool Calling Integration |
| 7 | WP4.6 | Max Steps & Graceful Termination |
| 8 | WP4.7 | Observer / Step Hook |
| 9 | Integration testing | Complete Phase 4 |
| 10 | Documentation and handover | Phase 4 completion report |

The actual implementation may introduce small internal adjustments if required, but public contracts and approved design decisions must remain unchanged unless separately reviewed and approved.

---

# 18. Known Limitations

The following limitations are accepted for the MVP:

1. Conversation history is stored in memory and is not persistent.
2. Conversation history has no automatic size limit.
3. History may contain large file or image Base64 payloads.
4. No automatic context pruning.
5. No automatic LLM retry.
6. No run timeout or cancellation token.
7. AgentLoop is not thread-safe.
8. Tool execution is sequential.
9. LoopDetector does not include Tool Results in its fingerprint.
10. JSON values `1` and `1.0` may produce different fingerprints.
11. SkillSelector does not currently normalize Vietnamese diacritics.
12. NativeEnvironment is not a security sandbox.
13. Runtime behavior of the exact Ollama model tag must be verified through integration testing.

---

# 19. Acceptance Criteria

Phase 4 is considered complete when:

- [ ] Approved Phase 2 corrective changes are implemented.
- [ ] Phase 2 regression tests pass.
- [ ] Phase 3 regression tests pass.
- [ ] Conversation History works correctly.
- [ ] AgentLoop follows the approved Template Method design.
- [ ] Native Tool Calling works through existing interfaces.
- [ ] Multiple Tool Calls execute sequentially.
- [ ] ToolResultSerializer is reused.
- [ ] LoopDetector handles Generic Repeat and Ping-Pong.
- [ ] Tool batch preflight works correctly.
- [ ] Max Steps and Max Tool Calls are enforced.
- [ ] Graceful termination works for all defined reasons.
- [ ] Observer events and exception handling work correctly.
- [ ] Unit tests and integration tests pass.
- [ ] Documentation is updated.
- [ ] Phase 4 handover report is completed.

---

# 20. Approval Record

| Item | Status |
|---|---|
| Phase 4 Design Specification v1.1 | APPROVED |
| Architecture v1.0 compatibility | APPROVED |
| Phase 2 corrective changes | APPROVED |
| Native Tool Calling | APPROVED |
| Conversation History design | APPROVED |
| LoopDetector design | APPROVED |
| Tool batch preflight | APPROVED |
| Observer design | APPROVED |
| No ExecTool in Phase 4 | APPROVED |

**Final Status: APPROVED FOR IMPLEMENTATION**

This document is the approved design baseline for Phase 4.

Any changes to approved architecture, public interfaces, execution invariants, or security boundaries require a separate review and explicit approval before implementation.
