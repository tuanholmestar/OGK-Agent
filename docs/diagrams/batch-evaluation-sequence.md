# Batch Evaluation Sequence Diagram

Shows HarnessRunner -> Dataset -> AgentLoop -> Trajectory -> Evaluator -> Result
Aggregation -> JSON export for a benchmark batch.

```mermaid
sequenceDiagram
    autonumber
    participant Main as main / example
    participant Batch as BatchRunner
    participant Dataset as Dataset (dataset.json)
    participant Runner as HarnessRunner
    participant Agent as AgentLoop
    participant LLM as LLMClient
    participant Tool as ToolRegistry / Tools
    participant Traj as TrajectoryCollector
    participant Eval as Evaluator (Keyword|Functional)
    participant Summary as compute_batch_summary
    participant Export as JSON export (trajectories, batch_summary.json, run_manifest.json)

    Main->>Batch: run(tasks, output_directory)
    Batch->>Dataset: load tasks (TaskLoader)
    Dataset-->>Batch: vector<TaskDefinition>
    Batch->>Batch: create unique output_directory, run_id
    loop for each task
        Batch->>Runner: run_task(task)
        Runner->>Runner: create workspace + NativeEnvironment + SQLiteMemoryStore + ToolRegistry + policy
        Runner->>Agent: run(task.instruction)
        Agent->>LLM: chat(...) [may call tools via ToolRegistry/Tools]
        LLM-->>Agent: responses
        Agent-->>Runner: AgentRunResult{final_response, termination_reason}
        Runner->>Traj: collect steps/actions/tool_results/latency/tokens
        Traj-->>Runner: Trajectory
        Runner->>Eval: evaluate(task, Context{final_response, environment, trajectory})
        alt evaluator throws / infra error
            Eval-->>Runner: EvaluationResult{Error}
        else blocked precondition (e.g. tool evidence without trajectory)
            Eval-->>Runner: EvaluationResult{Blocked}
        else normal
            Eval-->>Runner: EvaluationResult{Pass|Fail}
        end
        Runner->>Runner: trajectory.evaluation = evaluation; trajectory.success = (Pass)
        Runner->>Export: save trajectory JSON
    end
    Batch->>Summary: compute_batch_summary(trajectories)
    Summary-->>Batch: totals, success rates (overall and evaluable), latency, tokens, blocked
    Batch->>Export: write batch_summary.json + run_manifest.json
    Batch-->>Main: BatchResult{trajectories, summary}
```

Notes:
- PASS counts only `EvaluationStatus::Pass`. ERROR, BLOCKED, and FAIL are reported
  separately and are never counted as PASS (overall success rate = passed/total).
- The trajectory (including tool actions/results) is passed to the evaluator so
  tool-aware predicates (`tool_called`, `tool_succeeded`) can verify real tool use.