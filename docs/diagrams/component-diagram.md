# Component Diagram

High-level layers. Arrows are "depends on / uses" (top-down dependency
direction). Implementations of interfaces are shown with `` implements ``.

```mermaid
flowchart TB
    subgraph LLM["LLM Layer"]
        LLMClient["LLMClient (interface)"]
        OllamaClient["OllamaClient"]
        StrataClient["StrataClient (Cerebras/OpenAI-compatible)"]
        OllamaClient -.->|implements| LLMClient
        StrataClient -.->|implements| LLMClient
        Http["HttpClient (interface)"]
        Curl["CurlHttpClient"]
        Http -.->|implements| Curl
        LLMClient -.->|uses| Http
    end

    subgraph Agent["Agent Layer"]
        AgentLoop["AgentLoop (ReAct skeleton)"]
        LoopDetector["LoopDetector"]
        Observer["AgentObserver (hook)"]
        AgentLoop -.->|uses| LoopDetector
        AgentLoop -.->|emits| Observer
    end

    subgraph Tool["Tool Layer"]
        Tool["Tool (interface)"]
        ToolRegistry["ToolRegistry"]
        ToolPolicy["ToolPolicy"]
        ToolImpls["Tool implementations<br/>Calculator, WriteFile, ReadFile, Exec,<br/>MemorySave/Search, WebSearch, VisionAnalyze,<br/>TodoList, Clarify"]
        ToolRegistry -->|owns unique_ptr| ToolImpls
        ToolRegistry -->|uses| ToolPolicy
        ToolRegistry -.->|abstract| Tool
        ToolImpls -.->|abstract| Tool
    end

    subgraph Env["Environment Layer"]
        Environment["Environment (interface)"]
        NativeEnv["NativeEnvironment"]
        MemoryStore["MemoryStore (interface)"]
        SQLiteStore["SQLiteMemoryStore"]
        Environment -.->|implements| NativeEnv
        MemoryStore -.->|implements| SQLiteStore
        ToolImpls -.->|uses| Environment
        ToolImpls -.->|uses| MemoryStore
    end

    subgraph Skill["Skill Layer"]
        SkillLoader["SkillLoader"]
        SkillSelector["SkillSelector"]
        SkillInjector["SkillInjector"]
        SkillFront["SkillFrontMatterParser"]
        SkillLoader --> SkillFront
        SkillInjector --> SkillSelector
        SkillSelector --> SkillLoader
    end
    AgentLoop -.->|uses| SkillInjector

    subgraph Infra["Infrastructure Layer"]
        Json["nlohmann/json"]
        Sqlite["SQLite"]
        CurlLib["libcurl"]
        Curl -.->|uses| CurlLib
        SQLiteStore -.->|uses| Sqlite
        Json -.->|used by| LLMClient
        Json -.->|used by| ToolRegistry
    end

    subgraph Eval["Evaluation Layer"]
        Evaluator["Evaluator (interface)"]
        KeywordEval["KeywordEvaluator"]
        FunctionalEval["FunctionalEvaluator"]
        Evaluator -.->|implements| KeywordEval
        Evaluator -.->|implements| FunctionalEval
        Trajectory["Trajectory / StepRecord"]
        Harness["HarnessRunner / BatchRunner"]
        Harness -->|produces| Trajectory
        Harness -->|uses| Evaluator
        FunctionalEval -.->|reads| Trajectory
    end

    AgentLoop -->|is driven by| Harness
    AgentLoop -.->|abstract| ToolRegistry
```

Dependency-direction rules (approved boundaries):
- Tools do not depend on AgentLoop; AgentLoop depends on the Tool abstraction/registry.
- Evaluators do not depend on how the Agent executed; they read the Trajectory/Environment.
- AgentLoop does not include Harness; Harness drives AgentLoop and observes it.
- All infrastructure (curl, sqlite, json) is confined to the infrastructure layer.