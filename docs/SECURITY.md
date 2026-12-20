# Security

Status: design and implementation audit. This document describes the security
model and known limitations. It is not a claim of absolute safety or a
certified sandbox.

## 1. Scope and trust boundaries

OGK-Agent is a local C++ framework that:

- Sends tasks and conversation data to an LLM backend (Ollama or an
  OpenAI-compatible/Strata endpoint).
- Lets the model request tool calls through a structured tool-calling protocol.
- Executes registered tools in the local process/OS context.
- Writes/reads files inside an optional workspace root and stores memory in
  SQLite.

Trust boundaries:

1. **LLM output is untrusted.** Tool names, arguments, and model text are data,
   not instructions with ambient authority. Tool arguments are validated and
   passed to a registry; they never control process launch configuration such
   as executable path, environment, or timeout.
2. **Tool implementations are trusted code** registered by the application
   (composition root). The framework does not load tool plugins dynamically.
3. **The host OS is the real sandbox boundary.** A tool runs with the
   privileges of the OGK-Agent process. Path confinement limits file operations
   to a workspace root; it does not remove OS permissions.
4. **Network egress** is determined by configured endpoints and the HTTP
   client. The framework does not provide an egress firewall.

## 2. Secrets and credentials

- API keys are read from environment variables (for example
  `OGK_CEREBRAS_API_KEY`, or the env var named by
  `StrataClientConfig::api_key_env`). They are not CLI arguments, source
  constants, or logs.
- `StrataClient` rejects a missing/empty key when `api_key_required` is true.
- Clients do not print request headers or API keys. Error paths expose HTTP
  status/kind, not header values.
- Do not commit `.env` files, keys, or real trajectories containing secrets.
  `.gitignore` excludes logs, build outputs, and benchmark result directories;
  it is not a substitute for not writing secrets.
- Benchmark history stores sanitized per-task snapshots. Raw assistant text and
  tool results are not stored in the history database or dashboard. Secret
  sanitization is applied to CLI/DB outputs, but the operator should still
  avoid putting secrets in task inputs or file contents.

## 3. Tool permissions and execution policy

- `ToolRegistry` owns tool lifetime and resolves tools by name. Unknown tools
  and policy-denied tools fail without executing.
- `ToolPolicy` supports an allowlist and denylist. Deny wins when both apply;
  the effective policy is configured by the application, not by the LLM.
- `ExecTool` runs an executable with a separate argument vector through
  `Environment::run_process`. It is not a shell: no shell parsing, expansion,
  pipes, redirection, or command substitution. The executable and arguments
  come from trusted configuration/the tool contract, not from a shell string.
- `NativeEnvironment` enforces an executable allowlist (absolute paths),
  a workspace working directory, per-process timeout, stdout/stderr limits,
  and process cleanup on timeout/output limits. `ExecTool` additionally
  validates input sizes/counts and rejects NUL bytes.
- A zero output limit means stop the process on the first output byte. Output
  limits are truncation/stop bounds, not a guarantee about what the process
  produced internally.
- `ExecTool` does not contain its own executable allowlist; the environment's
  allowlist is the control. Configuration is trusted and must be set by the
  operator/composition root.
- File tools (`read_file`, `write_file`) go through `Environment`.
  `NativeEnvironment` requires non-empty relative paths, rejects absolute
  paths and parent traversal, and uses OS-level directory handles/openat-style
  resolution on Linux and handle-based resolution on Windows so that a
  replaced intermediate directory cannot escape the root during resolution
  (where the OS primitives support that guarantee). Symlink/junction behavior
  depends on the OS and the workspace contents; do not rely on path string
  checks alone.
- Memory tools write/read the application's SQLite store. They are not a
  substitution for OS access control; the database file should have normal
  filesystem permissions.

### What ExecTool is not

- It is **not** a complete sandbox. It does not seccomp, namespaces, containers,
  cgroups, Windows job objects with full limits, or user/mount isolation unless
  the surrounding deployment provides them.
- It cannot prevent a permitted program from reading files outside the
  workspace if that program itself has OS access (for example, `cmd`,
  `powershell`, `curl`, `type`, or a compiler/script interpreter). The
  executable allowlist is therefore the primary control; allow only trusted,
  minimal executables.
- Windows and Linux differ in process/job semantics, path handling, symlink
  behavior, and signal termination. Do not assume identical guarantees across
  platforms. The framework documents limits rather than claiming parity.

## 4. HTTP and LLM client safety

- Base URLs are validated/normalized. `StrataClient` rejects credentials,
  query/fragment components, spaces, and unsafe endpoint shapes where
  applicable, and avoids duplicated path segments.
- Timeouts, connection limits, response size limits, and HTTP error mapping
  are implemented. Malformed JSON and non-success statuses map to tool/LLM
  errors instead of undefined behavior.
- TLS behavior is delegated to libcurl/the platform. Operators must keep
  certificates/trust stores current. Do not disable certificate verification
  in production without a compensating control.
- The HTTP client does not follow arbitrary redirects to uncontrolled
  destinations by default; configure and review redirect policy for any
  production endpoint. (Verify the exact client policy for your deployment.)

## 5. Input validation and resource handling

- Tool arguments are JSON parsed/validated per tool schema; invalid arguments
  return a failed `ToolResult` with an error code/path rather than crashing.
- Executable path/argument sizes and counts are bounded before execution.
- Process output is capped; timeouts terminate the child and report the stop
  reason. Resource cleanup is attempted on failure paths.
- File reads/writes are bounded by tool configuration and workspace rules;
  huge inputs can still consume memory/IO according to the implementation and
  environment limits. Apply OS/container limits for untrusted workloads.
- Exception safety: RAII owners (`unique_ptr`/`shared_ptr`), stack handles,
  and explicit cleanup are used. Observers are isolated from run failures
  (observer exceptions become diagnostics) but allocation failure propagates.

## 6. Known limitations and residual risks

- **No complete sandbox.** A permitted executable can perform whatever its
  privileges allow. Treat tool execution as privileged code execution.
- **Prompt injection** can make the model request allowed tools with
  adversarial arguments. Policy, validation, and human review reduce but do
  not eliminate this.
- **Live Strata/Kaggle behavior** (tool-calling fidelity, vision support,
  rate limits, exact endpoint/model availability) is not verified without
  credentials/endpoint. A provider may change response formats.
- **Local Windows execution** may be blocked by Application Control/WDAC for
  unsigned binaries (WinError 4551). This is an environment policy, not a
  framework vulnerability; CI is authoritative.
- **Dependency vulnerabilities** were not scanned with a dedicated SCA tool in
  this delivery. Pinned dependencies (nlohmann/json v3.11.3, libcurl, SQLite3)
  should be reviewed/scanned in your supply-chain process.
- **Logging** may include task text and tool arguments if the application
  configures verbose logging. Keep logs access-controlled and redact secrets.
- **Arbitrary file contents** can be read/written within the workspace by
  design. Do not expose the workspace to untrusted users or mount sensitive
  paths into it.

## 7. Secure configuration checklist

1. Set API keys via the environment/secret manager, not files in the repo.
2. Set an explicit `ToolPolicy` allowlist for production; deny by default where
   the policy model supports it.
3. Restrict the `NativeEnvironment` executable allowlist to required tools.
4. Use a dedicated workspace directory with minimal permissions.
5. Keep timeouts/output limits and max tool calls/steps low enough for the
   threat model.
6. Use HTTPS/verified TLS for remote endpoints; do not send credentials over
   plain HTTP except localhost development.
7. Review benchmark/history outputs before sharing; they may contain task text.
8. Run dependency/SCA scans and keep CI/build tooling current.

## 8. Reporting

Report security issues privately to the project maintainer. Include the tool,
input shape, configuration, platform, and reproduction steps. Do not include
live credentials in the report.