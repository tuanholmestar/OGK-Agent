# Class Diagram

Source of truth: tracked headers under `include/ogk/`. This diagram reflects the
implemented classes only. `StrataClient` was implemented in WP7.5 over the
existing `LLMClient` interface; `OllamaClient` remains unchanged.

```mermaid
classDiagram
    direction LR

    class LLMClient {
        <<interface>>
        +chat(request) ChatResponse*
    }

    class OllamaClient {
        -OllamaClientConfig config_
        -shared_ptr<HttpClient> http_client_
        +chat(request) ChatResponse
    }

    class StrataClient {
        -StrataClientConfig config_
        -shared_ptr<HttpClient> http_client_
        -string api_key_
        +chat(request) ChatResponse
    }

    LLMClient <|-- OllamaClient
    LLMClient <|-- StrataClient

    class HttpClient {
        <<interface>>
        +send(request) HttpResponse*
    }
    class CurlHttpClient {
        +send(request) HttpResponse
    }
    HttpClient <|-- CurlHttpClient

    class Tool {
        <<interface>>
        +name() string*
        +description() string*
        +parameters() json*
        +execute(args) ToolResult*
    }
    class CalculatorTool
    class WriteFileTool
    class ReadFileTool
    class ExecTool
    class MemorySaveTool
    class MemorySearchTool
    class WebSearchTool
    class VisionAnalyzeTool
    class TodoListTool
    class ClarifyTool
    Tool <|-- CalculatorTool
    Tool <|-- WriteFileTool
    Tool <|-- ReadFileTool
    Tool <|-- ExecTool
    Tool <|-- MemorySaveTool
    Tool <|-- MemorySearchTool
    Tool <|-- WebSearchTool
    Tool <|-- VisionAnalyzeTool
    Tool <|-- TodoListTool
    Tool <|-- ClarifyTool

    class ToolRegistry {
        -unique_ptr<ToolPolicy> policy_
        -map<string, unique_ptr<Tool>> tools_
        +register_tool(tool)
        +get_definitions() vector~ToolDefinition~
        +execute(name, args) ToolResult
    }
    class ToolPolicy {
        +set_allowlist(names)
        +set_denylist(names)
        +is_allowed(name) bool
    }
    ToolRegistry o-- ToolPolicy
    ToolRegistry o-- Tool

    class Environment {
        <<interface>>
        +read_text(path) string*
        +write_text(path, content, overwrite)*
        +read_binary(path) vector~byte~*
        +run_process(req) ProcessResult*
    }
    class NativeEnvironment {
        +read_text(path) string
        +write_text(path, content, overwrite)
        +run_process(req) ProcessResult
    }
    Environment <|-- NativeEnvironment

    class SkillLoader
    class SkillSelector
    class SkillInjector
    class SkillFrontMatterParser

    class AgentLoop {
        -Dependencies deps_
        -AgentConfig config_
        +run(request) AgentRunResult
        +add_observer(observer)
    }
    class AgentObserver {
        <<interface>>
        +on_event(event)*
    }
    class LoopDetector
    class ToolResultSerializer
    AgentLoop o-- AgentObserver
    AgentLoop o-- ToolRegistry
    AgentLoop o-- LoopDetector
    AgentLoop o-- SkillInjector
    AgentLoop o-- ToolResultSerializer

    class Evaluator {
        <<interface>>
        +evaluate(task, ctx) EvaluationResult*
    }
    class KeywordEvaluator
    class FunctionalEvaluator
    Evaluator <|-- KeywordEvaluator
    Evaluator <|-- FunctionalEvaluator

    class Trajectory {
        +vector~StepRecord~ steps
        +optional~EvaluationResult~ evaluation
        +to_json() json
    }
    class StepRecord {
        +size_t step_id
        +vector~ToolActionRecord~ actions
        +vector~ToolResultRecord~ tool_results
    }
    Trajectory o-- StepRecord

    class HarnessRunner {
        +run_task(task) Trajectory
    }
    class BatchRunner {
        +run(tasks, out_dir) BatchResult
    }
    HarnessRunner --> Trajectory
    BatchRunner --> HarnessRunner
```

Notes:
- `ToolRegistry` owns `Tool` instances via `std::unique_ptr` (composition/ownership).
- `AgentLoop` depends on abstractions (`ToolRegistry`, `LoopDetector`,
  `SkillInjector`, `ToolResultSerializer`, `AgentObserver`) and does not include
  `HarnessRunner`; `HarnessRunner` depends on `AgentLoop` (dependency inversion
  for the observer/hook boundary).
- `StrataClient` and `OllamaClient` both implement the frozen `LLMClient` interface.