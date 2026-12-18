# Agent Run Sequence Diagram

Shows a single agent task: Task -> AgentLoop -> LLMClient -> Provider ->
response -> ToolRegistry -> Tool -> Environment -> tool result -> AgentLoop ->
final response. Tool calls and final answers are distinguished.

```mermaid
sequenceDiagram
    autonumber
    participant Task as Task / HarnessRunner
    participant Loop as AgentLoop
    participant LLM as LLMClient (OllamaClient|StrataClient)
    participant Provider as LLM Provider (Ollama|Cerebras/Strata)
    participant Registry as ToolRegistry
    participant Tool as Tool implementation
    participant Env as Environment (NativeEnvironment)
    participant Obs as AgentObserver / TrajectoryCollector

    Task->>Loop: run(AgentRunRequest{instruction})
    Loop->>Loop: build message history (system/user/tool)
    loop until final answer or limit/loop
        Loop->>LLM: chat(ChatRequest{messages, tools, options})
        LLM->>Provider: POST /chat completions
        Provider-->>LLM: ChatResponse (content and/or tool_calls)
        LLM-->>Loop: ChatResponse
        Loop->>Obs: on_event(assistant_content / usage)
        alt tool_calls present
            Loop->>Registry: execute(tool_name, arguments)
            Registry->>Registry: check ToolPolicy + schema
            Registry->>Tool: execute(arguments)
            Tool->>Env: read/write/run_process (as needed)
            Env-->>Tool: result / bytes
            Tool-->>Registry: ToolResult
            Registry-->>Loop: ToolResult
            Loop->>Obs: on_event(tool call + result)
            Loop->>Loop: append tool message to history
        else final answer (no tool_calls)
            Loop-->>Task: AgentRunResult{final_response, termination_reason}
            Loop->>Obs: on_event(final)
        end
        Loop->>Loop: loop detector check / max_steps check
    end
```

Distinction: a turn with `tool_calls` is an **action** (tool execution); a turn
with content and no tool calls is the **final answer**. The loop stops on a final
answer, max_steps, loop detection, or an infrastructure error.