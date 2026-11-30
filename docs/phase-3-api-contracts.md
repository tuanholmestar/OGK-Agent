# Phase 3 API Contracts

**Version:** Draft  
**Status:** Design Draft  
**Language:** C++23  
**Scope:** Proposed minimum API contracts for ToolRegistry, Environment, HttpClient, MemoryStore, and UserInteraction.

## 1. Status and constraints

This document records API proposals needed to complete Phase 3 design review. It does not change Architecture v1.0, the Approved Interface Specification, CT-01–CT-11, P3-D01–P3-D49, or Phase 2 public interfaces.

The following are existing approved constraints, not new decisions in this document:

- ToolRegistry owns registered Tools using `std::unique_ptr`, validates and caches each Tool schema at registration, uses one ToolPolicy for both definitions and execution, filters definitions to permitted Tools, and sorts definitions by name.
- Execution order is lookup, policy, validation, then execution. The Registry is synchronous and not thread-safe.
- NativeEnvironment is not a complete sandbox. Linux is the fully supported platform for Phase 3; Windows process execution is not guaranteed equivalent.
- HttpClient has a CurlHttpClient production implementation and a test-only MockHttpClient. OllamaClient keeps its existing constructor and adds a dependency-injection overload accepting `std::unique_ptr<HttpClient>`; internally it stores the dependency in `std::shared_ptr<HttpClient>` to preserve copyability. The public LLMClient interface does not change.
- MemoryTool uses MemoryStore; SQLiteMemoryStore uses parameterized SQL. MVP memory search uses SQLite LIKE, not FTS5.
- ClarifyTool uses UserInteraction, does not call `cin` or `cout`, and returns `InteractionUnavailable` when no provider is available.
- P3-D50, P3-D51, and P3-D52 are Approved in the Overall Design: UTF-8 process output behavior, calculator precedence, and TodoList capacity 100. Detailed contracts beyond those approved statements remain Proposed/TBD.

Unless explicitly marked Approved in its section, API names, signatures, field shapes, exception semantics, limits, and behaviors below are **Proposed** or **TBD**, not Approved.

## 2. ToolRegistry

### 2.1. Proposed public surface

```cpp
namespace ogk::tools
{
    struct ToolDefinition
    {
        std::string name;
        std::string description;
        nlohmann::json parameters;
    };

    class ToolRegistry
    {
    public:
        explicit ToolRegistry(ToolPolicy policy = {});

        void register_tool(std::unique_ptr<Tool> tool);

        std::vector<ToolDefinition> get_definitions() const;

        ToolResult execute(
            std::string_view tool_name,
            const nlohmann::json& arguments
        );
    };
}
```

The proposed Registry owns its ToolPolicy value. Composition Root configures that policy before constructing the Registry. Both `get_definitions()` and `execute()` consult that same stored policy. This is a proposed ownership choice; exact construction/configuration API remains subject to review.

No public raw-pointer lookup or unregister API is proposed. Name lookup is internal to execution so callers do not retain references whose lifetime can be invalidated. The Overall Design draft lists unregister as a Registry responsibility, but no approved API signature or lifecycle requirement is established; whether to expose unregister remains unresolved and no function is added here.

### 2.2. Registration and ownership

- On successful registration, the Registry owns the Tool.
- The Registry obtains `name()` and `parameters()`, validates the schema once, and caches the validated schema and validation state.
- A Tool schema that fails validation raises `ToolConfigError`; it is not converted to a per-call `ToolResult`.
- A null Tool pointer and duplicate Tool name are Proposed configuration errors. Proposed behavior is to throw `ToolConfigError`; whether duplicate registration may replace an existing Tool is not approved, and this proposal rejects replacement.
- Exact behavior for a Tool whose `name()` or `parameters()` throws during registration is TBD; it must not leave a partially registered entry.
- Tool names are exact and case-sensitive under the Approved ToolPolicy contract.

### 2.3. Definitions

`get_definitions()` returns a value containing `{name, description, parameters}` for each permitted Tool only. Results are sorted in ascending Tool-name order. A denied Tool is not exposed to the LLM.

The returned definitions are snapshots; callers do not receive mutable references to Registry-owned Tools or cached schemas.

### 2.4. Execution

`execute(name, arguments)` follows this exact order:

1. Lookup by exact Tool name. Missing Tool returns `ResourceNotFound`.
2. Check the Registry's ToolPolicy. Denial returns `PermissionDenied`.
3. Validate arguments using the schema validated and cached at registration. Failure returns `InvalidArguments` with the validator's first error and JSON Pointer path.
4. Invoke `Tool::execute()`.
5. Return the ToolResult. An unexpected exception is logged internally and converted to `InternalError`; raw exception details are not exposed to the LLM.

Expected business errors are returned by the Tool as ToolResult. `ToolConfigError` remains a configuration exception, not an ErrorCode.

### 2.5. Execution model and tests

The Registry is synchronous and not thread-safe. Concurrent registration, policy mutation, or execution against one Registry is unsupported.

Proposed contract tests:

| Case | Expected result |
|---|---|
| Register a valid Tool | Schema validated once; Tool becomes Registry-owned |
| Register invalid schema | `ToolConfigError`; Tool is not exposed in definitions |
| Register duplicate name | Proposed `ToolConfigError`; existing registration is unchanged |
| Get definitions with default-deny policy | Empty list |
| Allow one of two Tools | Only the permitted Tool is returned, in stable name order |
| Execute missing name | `ResourceNotFound`; Tool is not called |
| Execute denied Tool | `PermissionDenied`; validation and Tool execution do not occur |
| Execute invalid arguments | `InvalidArguments`; Tool is not called |
| Tool returns expected error | Same ToolResult is returned |
| Tool throws unexpectedly | `InternalError`; exception detail is not returned to the LLM |

Duplicate-registration exception type and replacement semantics remain Proposed.

## 3. Environment and NativeEnvironment

### 3.1. Environment interface and NativeEnvironment API

The existing `Environment` interface and its public types remain unchanged. In
particular, `ProcessStopReason` includes `Signaled`, and `ProcessResult`
includes `signal_number`, in addition to the other fields declared in
`include/ogk/env/environment.hpp`.

`NativeEnvironment` implements the existing interface. Its constructor accepts
one workspace root, an executable allowlist, and an environment-variable
allowlist. The workspace root is canonicalized once at construction. The
executable allowlist contains absolute canonical paths; environment variables
must be explicitly allowlisted before a process implementation may expose
them.

`read_binary()` preserves raw bytes. `read_text()` validates UTF-8 and fails
with `ExecutionFailed` for invalid input; it does not return partial content
when a read or validation fails.

### 3.2. Process behavior

The approved design limits are a 10-second default timeout, a 60-second
maximum timeout, and 1 MiB maximum for each output stream. Executable and argv
remain separate; arbitrary shell command strings are prohibited. The
executable allowlist contains absolute canonical paths, and environment
variables are explicitly allowlisted. On Linux, timeout/output-limit
termination must clean up the process group, not only the parent.

Proposed API choice: timeout and byte limits are supplied by trusted Tool/Environment configuration, not by `exec` arguments. `exec` has no timeout field in its proposed JSON Schema. The configured timeout must be greater than zero and at most 60 seconds; the default is 10 seconds.

`ProcessResult` carries raw bytes so ExecTool can apply P3-D50. The proposed behavior for output validation and termination is detailed in `phase-3-tool-specs.md`. Exit code is absent when the process is forcibly terminated before a normal exit.

### 3.3. File behavior and remaining limitations

NativeEnvironment uses exactly one canonicalized workspace root. File paths
must be relative. Absolute paths, any `..` component, and symlinks in any path
component are rejected; file operations must remain below the workspace root.
Linux implementations use descriptor-relative operations and `O_NOFOLLOW`
where appropriate. TOCTOU remains a documented limitation; NativeEnvironment
is not a complete security sandbox.

`read_text()` returns UTF-8 text and maps invalid UTF-8 to `ExecutionFailed`.
It does not return partial content if reading or UTF-8 validation fails.
`read_binary()` preserves the exact bytes read.

Writes do not create missing parent directories. With `overwrite=false`, a
write creates the target only if it does not already exist. With
`overwrite=true`, an existing target may be overwritten; atomicity and
rollback are not guaranteed. The `overwrite` argument is applied by the Tool,
not by JSON Schema defaults.

Exact file-error mappings and process-launch error classification remain
unspecified. TOCTOU and platform-specific process guarantees beyond the
existing Linux support statement remain limitations.

Proposed tests include text read/write using FakeEnvironment; invalid UTF-8 read; missing/out-of-scope paths; overwrite on/off; absent parent directory; binary image read; process exit, timeout, output cap, invalid UTF-8 output, and process-group cleanup on Linux.

## 4. HttpClient — Approved Module A Contract

The API and behavior decisions in this section are **Approved** for Module A. They define the HTTP transport contract and its integration with OllamaClient; they do not approve proposals in other sections.

### 4.1. Request/response and error API

```cpp
namespace ogk::infrastructure
{
    struct HttpRequest
    {
        std::string method;
        std::string url;
        std::vector<std::pair<std::string, std::string>> headers;
        std::string body;
        std::chrono::milliseconds connect_timeout;
        std::chrono::milliseconds request_timeout;
        std::size_t response_limit_bytes;
    };

    struct HttpResponse
    {
        long status_code;
        std::vector<std::pair<std::string, std::string>> headers;
        std::string body;
    };

    class HttpClient
    {
    public:
        virtual ~HttpClient() = default;

        virtual HttpResponse send(
            const HttpRequest& request
        ) = 0;
    };

    enum class HttpErrorKind
    {
        InvalidRequest,
        Initialization,
        Connection,
        ConnectTimeout,
        RequestTimeout,
        ResponseTooLarge,
        Transport
    };

    class HttpClientError : public std::runtime_error
    {
    public:
        HttpClientError(
            HttpErrorKind kind,
            const std::string& message
        );

        HttpErrorKind kind() const noexcept;

    private:
        HttpErrorKind kind_;
    };
}
```

`CurlHttpClient` implements `HttpClient` using libcurl. `HttpClientError` is the transport error type; HTTP status codes are not represented by this exception.

### 4.2. CurlHttpClient behavior and responsibility

- Use RAII to release each CURL easy handle and header list.
- Preserve the existing `std::call_once` strategy for `curl_global_init`; do not call `curl_global_cleanup()` during normal client destruction.
- Configure connect and total request timeouts using `CURLOPT_CONNECTTIMEOUT_MS` and `CURLOPT_TIMEOUT_MS`, respectively.
- Enforce `response_limit_bytes` in the response write callback. If the limit is exceeded, fail with `HttpClientError` of kind `ResponseTooLarge`; never return a truncated body as a successful `HttpResponse`.
- Do not automatically follow redirects.
- Enable TLS certificate and hostname verification.
- Accept only HTTP and HTTPS URLs. Reject CRLF in request headers to prevent header injection.
- Return received HTTP responses, including 4xx and 5xx statuses, as `HttpResponse`. `HttpClient` reports transport-level failures through `HttpClientError`; it does not interpret HTTP status as an error.

`HttpClient` owns transport setup, request transmission, response collection, and transport-level failure reporting. It does not interpret Ollama payloads or map HTTP status codes to LLM errors.

### 4.3. MockHttpClient

`MockHttpClient` is test-only and must not be added to production library sources. It queues responses and simulated `HttpClientError` failures, records request history, and reports an explicit test failure/error if `send()` is called with an empty queue.

### 4.4. OllamaClient integration and error mapping

Preserve the existing constructor and add the dependency-injection overload:

```cpp
explicit OllamaClient(const OllamaClientConfig& config);

OllamaClient(
    const OllamaClientConfig& config,
    std::unique_ptr<ogk::infrastructure::HttpClient> http_client
);
```

The DI constructor transfers the supplied `unique_ptr` into an internal `std::shared_ptr<HttpClient>`. The existing constructor continues to provide the default CurlHttpClient. Append this field to the end of `OllamaClientConfig` without reordering or changing existing fields:

```cpp
std::size_t response_limit_bytes = 16 * 1024 * 1024;
```

Do not change the public `LLMClient` interface. `OllamaClient` owns Ollama request serialization and response parsing, handles HTTP status codes, and maps each non-2xx response to the existing `ApiError`. It translates `HttpClientError` to the existing Phase 2 LLM errors as follows:

| `HttpErrorKind` | OllamaClient mapping |
|---|---|
| `InvalidRequest` | `InvalidRequestError` |
| `Initialization` | `LLMError` |
| `Connection` | `ConnectionError` |
| `ConnectTimeout` | `TimeoutError(TimeoutKind::Connect)` |
| `RequestTimeout` | `TimeoutError(TimeoutKind::Request)` |
| `ResponseTooLarge` | `LLMError` |
| `Transport` | `LLMError` |

### 4.5. Existing constraints for other HTTP consumers

These existing WebSearchTool constraints are unchanged by the Module A approval:

- Obtain the SearXNG endpoint from external configuration; do not hardcode a public instance.
- Configure SearXNG JSON output. Treat search results as untrusted data, not Agent instructions.
- Numeric WebSearch timeout, result, and content limits remain Proposed/TBD, not Approved.
- Live SearXNG integration remains conditional on a suitable environment and must be reported `NOT RUN` when omitted.

### 4.6. Required tests

- CurlHttpClient: successful response; preserve non-2xx status as `HttpResponse`; connection and both timeout kinds; reject unsupported schemes and CRLF header injection; enforce the response limit without returning truncated success; do not follow redirects; verify TLS certificate and hostname checks.
- MockHttpClient: queued responses and simulated errors, request history, and explicit failure for an empty queue.
- OllamaClient: preserve existing constructor behavior; test dependency injection, non-2xx to `ApiError`, every `HttpErrorKind` mapping, response-limit forwarding, and existing request serialization/response parsing.
- Verify that the public `LLMClient` interface remains unchanged and that `OllamaClient` remains copyable.

### 4.7. Remaining TBD

- Exact validation rules for timeout and response-limit values.
- Response-header case normalization, duplicate-header representation, and ordering.
- Exact error message text and the detailed classification of individual libcurl failures as `Connection` versus `Transport`.
- URL parsing edge cases beyond accepting HTTP/HTTPS and rejecting other schemes.

## 5. MemoryStore

### 5.1. Proposed record and operations

```cpp
namespace ogk::infrastructure
{
    struct MemoryRecord
    {
        std::int64_t memory_id;
        std::string content;
        std::vector<std::string> tags;
        std::int64_t created;
    };

    class MemoryStore
    {
    public:
        virtual ~MemoryStore() = default;

        virtual MemoryRecord save(
            std::string_view content,
            const std::vector<std::string>& tags
        ) = 0;

        virtual std::vector<MemoryRecord> search(
            std::string_view query,
            std::size_t limit
        ) = 0;
    };
}
```

These method names and signatures are Proposed. `memory_id` remains int64 and `created` is Unix timestamp UTC seconds, consistent with the Overall Design. MemoryTool depends on MemoryStore and does not issue SQLite queries directly. SQLiteMemoryStore uses parameterized SQL.

### 5.2. Search and persistence decisions

MVP search uses SQLite LIKE; FTS5 is not required. The exact matching semantics are Proposed:

- Candidate behavior: literal substring matching by wrapping the escaped query in `%...%`.
- Candidate escaping: escape `%`, `_`, and the selected escape character so they are treated literally.
- Candidate case behavior: SQLite's default LIKE behavior (ASCII case-insensitive; non-ASCII case behavior follows SQLite build/configuration).
- Candidate ordering: `created` descending, then `memory_id` descending for deterministic ties.
- Candidate duplicate behavior: allow duplicate content; no deduplication or uniqueness guarantee.

Those candidates are not Approved. Empty query behavior, tags filtering, transaction boundaries, schema migration, storage errors, and result-limit enforcement remain TBD. Proposed save/search tests cover persistence, tags, literal wildcard characters, case behavior, ordering ties, limit, empty query, duplicate content, and database failure.

## 6. UserInteraction

### 6.1. Proposed abstraction

```cpp
namespace ogk::tools
{
    struct InteractionRequest
    {
        std::string question;
        std::vector<std::string> options;
    };

    enum class InteractionKind
    {
        FreeText,
        SelectedOption,
        Cancelled
    };

    struct InteractionResult
    {
        InteractionKind kind;
        std::string answer;
        std::optional<std::size_t> selected_option_index;
    };

    class UserInteraction
    {
    public:
        virtual ~UserInteraction() = default;
        virtual InteractionResult ask(
            const InteractionRequest& request
        ) = 0;
    };
}
```

Names and shapes are Proposed. ClarifyTool uses this abstraction and must not call `cin` or `cout`. If no provider exists, ClarifyTool returns the existing `InteractionUnavailable` ErrorCode.

The following remain Proposed/TBD and must not be inferred from empty strings or null values: cancellation representation; whether free-text answers may be empty; whether selected option is returned by index, exact text, or both; provider timeout behavior; and whether a provider error is an interaction failure or an unexpected exception.

Proposed tests cover free-text response, selected choice, zero options, cancellation, empty response, missing provider, provider timeout, and provider exception. Expected ToolResult data for cancellation and empty answers remains unapproved pending the Tool Specs decisions.

## 7. Dependency direction and readiness

Proposed dependency direction, consistent with the Overall Design:

- Tools depend on Environment, HttpClient, MemoryStore, LLMClient (vision only), or UserInteraction through injected abstractions.
- NativeEnvironment, CurlHttpClient, SQLiteMemoryStore, and concrete interaction providers implement or fulfill those abstractions.
- ToolRegistry owns Tools and applies ToolPolicy and schema validation; Tools do not call the Registry or AgentLoop.
- No Phase 2 public interface is changed.

This document is **Design Draft**. Its API signatures and unresolved behavior require review and approval before implementation. This draft does not mark its Proposed contracts Approved.
