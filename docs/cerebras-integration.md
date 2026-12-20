# Cerebras / Strata Integration (WP7.5)

This document describes how the `qwen4-35b-a3b-balanced` model is expected to be
driven through OGK-Agent, what is verified, and what remains blocked because the
live provider contract cannot be exercised from this environment.

> **Important:** No API key is stored, logged, or hardcoded. Credentials are read
> only from environment variables at runtime.

---

## 1. Provider information

| Item | Value |
|------|-------|
| Model identifier | `qwen4-35b-a3b-balanced` |
| Model description | Qwen3.5-Balanced |
| Provider | Cerebras (OpenAI-compatible Chat Completions) |
| Alternative (self-hosted, per assignment guidance) | Strata on Kaggle (Ollama-compatible) |

The assignment recommends a self-hosted Qwen4-35B-A3B via Strata on Kaggle as a
self-hosted option. OGK-Agent does **not** switch backends automatically between
Cerebras and Kaggle/Strata; the provider is selected by configuration. The
architecture supports either because both speak an OpenAI-compatible chat
completions interface at the `LLMClient` boundary.

### Which class is implemented

The repository already contained a `StrataClient` stub (`include/ogk/llm/strata_client.hpp`,
`src/llm/strata_client.cpp`) implementing an **OpenAI-compatible** Chat
Completions client with dependency injection. WP7.5 implements
`StrataClient::chat()` fully and wires it into the build. Because Cerebras' chat
API is OpenAI-compatible, the same client can target Cerebras by changing the
base URL and model (see §6), **provided** the live Cerebras contract is verified
before use (see §7 BLOCKED items).

`StrataClient` reuses the existing `HttpClient`/`CurlHttpClient` abstraction and
nlohmann/json utilities. It does not duplicate HTTP transport and does not put
provider-specific logic into `AgentLoop` or `ToolRegistry`.

---

## 2. API protocol

The implemented protocol is the **OpenAI Chat Completions** HTTP API:

- Endpoint: `POST {base_url}{chat_completions_path}` (default path `/v1/chat/completions`).
- Auth: `Authorization: Bearer <api_key>` (when `api_key_required`).
- Content type: `application/json`.
- Streaming: disabled (`stream: false`) — OGK-Agent consumes a single response.

This is an OpenAI-compatible contract. Whether a specific provider supports every
field (tools, JSON mode, vision) is provider-specific and is recorded per feature
in §5; OGK-Agent does not assume support.

### Request mapping (`ChatRequest` -> JSON)

| OGK-Agent field | JSON field |
|-----------------|-----------|
| `request.model` or `config.model` | `model` |
| `messages` (in order) | `messages` (in order) |
| `request.tools` | `tools` (OpenAI function schema) + `tool_choice: "auto"` |
| `options.temperature` | `options.temperature` |
| `options.max_tokens` | `options.max_tokens` |
| `options.top_p` | `options.top_p` |
| `options.seed` | `options.seed` |
| `options.stop` | `options.stop` |
| `options.num_ctx` | *(omitted — Ollama-only, no OpenAI equivalent)* |

Message serialization:

- `TextContent` parts are serialized as OpenAI content parts; a single plain-text
  part uses the compact string form (`"content": "..."`) that most compatible
  servers expect. Multi-part content (text + image) uses the array form.
- `ImageContent` is serialized as `image_url` with a base64 data URL string.
- Assistant messages with tool calls emit `tool_calls` with `function.name` and
  `function.arguments` (arguments serialized as a JSON **string**, per OpenAI).
- Tool role messages emit `name` and `tool_call_id`.

### Response mapping (JSON -> `ChatResponse`)

| Provider field | OGK-Agent field |
|----------------|-----------------|
| `choices[0].message.role` | `message.role` |
| `choices[0].message.content` (string or array) | `message.content` |
| `choices[0].message.tool_calls[]` | `message.tool_calls[]` (`id`, `function.name`, `function.arguments` parsed to a JSON object) |
| `choices[0].finish_reason` | `finish_reason` |
| `usage.prompt_tokens` | `usage.input_tokens` |
| `usage.completion_tokens` | `usage.output_tokens` |

Tool-call arguments accept either a JSON object or a JSON string (parsed to an
object); a null arguments value becomes an empty object.

---

## 3. Authentication configuration

The API key is read from an environment variable at construction time:

- Default variable: `OGK_CEREBRAS_API_KEY` (configurable via `api_key_env`, e.g.
  set `api_key_env = "STRATA_API_KEY"` for a self-hosted endpoint that uses that name).
- If `api_key_required` is true and the variable is unset/empty, the constructor
  throws `InvalidRequestError`. There is no hardcoded fallback and no silent
  fallback to a different variable.
- The key is held in memory only and is never logged.

Environment variables used by the integration/live-test layer:

| Variable | Purpose |
|----------|---------|
| `OGK_CEREBRAS_API_KEY` | Cerebras API key (default `api_key_env`) |
| `OGK_CEREBRAS_BASE_URL` | Cerebras base URL/prefix (e.g. `https://api.cerebras.ai/v1`) |
| `OGK_CEREBRAS_MODEL` | Model id (default `qwen4-35b-a3b-balanced`) |
| `STRATA_API_KEY` | Alternative key name if you set `api_key_env` to it (self-hosted) |

> **Provider selection:** `make_llm_client()` selects a backend from
> `OGK_LLM_PROVIDER` without code changes. Construct `OllamaClient` or
> `StrataClient` directly only when you need provider-specific configuration.
> `StrataClient` reads its key from the env var named by
> `StrataClientConfig::api_key_env` (default `OGK_CEREBRAS_API_KEY`; override
> to `STRATA_API_KEY` for a self-hosted endpoint if you prefer), or from
> `OGK_LLM_API_KEY` when using `make_llm_client()`.

Do not pass API keys through chat or commit them. Use a secret manager or an
environment set by the deployment.

---

## 4. Supported / unsupported / limitations

Supported by the client implementation:

- Text generation (single and multi-turn).
- Conversation history preservation (roles and order).
- Tool calling (single and multiple tool calls) with argument parsing.
- HTTP status -> `ApiError`; transport/timeout -> `ConnectionError`/`TimeoutError`;
  malformed/invalid payload -> `ResponseParseError`; invalid config -> `InvalidRequestError`.
- Usage metadata when the provider returns it (never synthesized).

Not assumed / provider-specific (verify before relying on):

- Vision/multimodal: the client can carry image parts, but whether the model
  accepts them is a provider/model capability. This implementation does not
  enable or claim vision for `qwen4-35b-a3b-balanced`.
- JSON/schema mode, response format constraints: not forced by the client.
- Ollama-only options (`num_ctx`, etc.) are intentionally not mapped.

Known limitations:

- `stream: false` only; token-by-token streaming is not implemented.
- Token usage is reported only if the provider supplies it; OGK-Agent never
  fabricates provider usage numbers.
- The live Cerebras/Strata contract must be verified per endpoint (§7).

---

## 5. Feature compatibility status

| Feature | Status | Notes |
|---------|--------|-------|
| Text generation | Implemented (mock-verified) | Real-model run requires credential/endpoint (§7) |
| Conversation history | Implemented (mock-verified) | Roles/order preserved in serialization |
| Tool calling | Implemented (mock-verified) | Real model support must be verified live |
| Error handling | Implemented (mock-verified) | Missing key, HTTP errors, malformed JSON, missing choices |
| Token usage / latency | Usage from provider when present; latency measured by harness | Usage never synthesized |
| Vision/multimodal | NOT CLAIMED | Depends on provider/model capability; not enabled by default |

Mock tests prove the client's mapping and error handling. They do **not** prove
that a real provider supports tool calling, vision, or any specific field.

---

## 6. Configuration examples

Cerebras (OpenAI-compatible base URL or prefix) — **confirm the exact base URL
and that the model id is valid for your account/plan before relying on it**:

```bat
set OGK_CEREBRAS_API_KEY=<your-key>
set OGK_CEREBRAS_BASE_URL=https://api.cerebras.ai/v1
set OGK_CEREBRAS_MODEL=qwen4-35b-a3b-balanced
```

Self-hosted Strata/Ollama-style endpoint:

```bat
set OGK_CEREBRAS_API_KEY=<key-if-required>
set OGK_CEREBRAS_BASE_URL=http://localhost:11434/v1
set OGK_CEREBRAS_MODEL=qwen4-35b-a3b-balanced
```

The client accepts either a bare origin (`https://api.cerebras.ai`) or a prefix
that already includes `/v1`; it appends `/chat/completions` (or the configured
`chat_completions_path`) without duplicating a trailing path segment, so
`.../v1` does not become `.../v1/v1/...`.

These variables are read by a `StrataClient` you construct, or by
`make_llm_client()` when using `OGK_LLM_PROVIDER`. The exact Cerebras base
URL/path and model availability must be confirmed against current Cerebras
documentation/account; this repository does not hardcode them and will not guess.

---

## 7. Verification status and BLOCKED items

Mock HTTP integration tests (`ogk_strata_integration_tests`, 9 cases) pass and
cover: happy path + usage, request serialization (tools/options), tool-call
parsing, HTTP 500 -> `ApiError`, malformed JSON -> `ResponseParseError`, missing
choices -> `ResponseParseError`, usage mapping, and constructor validation
(bad base URL, empty model, missing API key).

### Runtime configuration and connectivity probe

OGK-Agent now supports unified runtime configuration through
`include/ogk/llm/runtime_config.hpp` and `src/llm/runtime_config.cpp`:

- `OGK_LLM_PROVIDER`, `OGK_LLM_BASE_URL`, `OGK_LLM_MODEL`,
  `OGK_LLM_API_KEY`, `OGK_LLM_TEMPERATURE`, `OGK_LLM_MAX_TOKENS`,
  `OGK_LLM_TIMEOUT_SECONDS`, `OGK_LLM_CONNECT_TIMEOUT_SECONDS`,
  `OGK_LLM_RESPONSE_LIMIT_BYTES`, and `OGK_LLM_CONFIG`.
- Legacy Cerebras variables (`OGK_CEREBRAS_API_KEY`, `OGK_CEREBRAS_BASE_URL`,
  `OGK_CEREBRAS_MODEL`) remain supported as fallbacks.
- `make_llm_client()` builds `OllamaClient` or `StrataClient` from the
  resolved configuration without code changes.
- `src/llm/llm_probe.cpp` and `examples/llm_probe.cpp` implement
  `ogk_llm_probe`, a benchmark-independent connectivity check. Use
  `scripts/setup-llm-env.ps1` to write a non-secret config file, prompt once
  for the API key in this session, build, and run the probe:

```powershell
. .\scripts\setup-llm-env.ps1 -Provider strata -BaseUrl https://api.cerebras.ai/v1 -Model qwen4-35b-a3b-balanced
```

The probe never logs or writes the API key; its JSON output excludes secrets.
Exit code 0 means the endpoint accepted a minimal chat completion.

Live testing against Cerebras or a real Strata endpoint is still **BLOCKED /
NOT RUN** in this environment because no live provider credential/endpoint was
available. Mock HTTP integration tests (`ogk_strata_integration_tests`, 9 cases)
pass and cover happy path + usage, request serialization, tool-call parsing,
HTTP errors, malformed JSON, missing choices, usage mapping, and constructor
validation.

To run live after configuring credentials:

- Cerebras: set the variables in §6 and run the live integration target with
  `OGK_REAL_CEREBRAS=1` and the verified base URL/model.
- Strata/Kaggle: start the Strata/Ollama endpoint, set `OGK_CEREBRAS_BASE_URL` to
  it, and run the same live target.

Do not commit keys. Do not treat mock success as proof of real-provider support.

---

## 8. Kaggle/Strata recommendation (assignment guidance)

The assignment recommends a self-hosted Qwen4-35B-A3B via Strata on Kaggle as a
self-hosted option. Trade-offs:

- **Cerebras API:** fast hosted inference; requires an account/key and a verified
  endpoint; not self-hosted, so it is less similar to the self-hosted recommendation.
- **Kaggle/Strata (self-hosted):** matches the self-hosted guidance; requires
  runtime/provisioning and a reachable endpoint.

OGK-Agent keeps the backend configurable and does **not** auto-switch. The
architecture (an `LLMClient` implementation over `HttpClient`) allows adding an
Ollama/Kaggle adapter later without changing `AgentLoop`, tools, or evaluators.
No extra adapter is implemented in this WP beyond the OpenAI-compatible
`StrataClient`, to avoid scope creep.

---

## 9. Files

- `include/ogk/llm/strata_client.hpp` — config/interface (unchanged public surface).
- `src/llm/strata_client.cpp` — implemented request/response mapping and errors.
- `CMakeLists.txt` — registers `strata_client.cpp` and the Strata integration test.
- `tests/strata_client_integration_tests.cpp` — mock integration tests (9 cases).
- `tests/mock_server.py` — adds `/v1/chat/completions` modes.
- `tests/run_integration_tests.py` — existing mock-server harness (reused).