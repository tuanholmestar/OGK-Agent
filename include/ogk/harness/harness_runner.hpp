#pragma once

#include <ogk/agent/agent_config.hpp>
#include <ogk/harness/task_definition.hpp>
#include <ogk/harness/trajectory.hpp>
#include <ogk/llm/llm_client.hpp>
#include <ogk/tools/exec_tool.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace ogk::harness {

struct HarnessConfig {
    std::string model;
    std::filesystem::path workspace_root;
    std::filesystem::path skills_directory = "skills";
    ogk::agent::AgentConfig agent_config{};
    std::vector<std::string> tool_allowlist;
    // Workspace grouping id: workspaces live under
    // <workspace_root>/<run_id>/<task_id>/. Empty means auto-generated
    // (fresh per run_task call, or one fresh id per BatchRunner run).
    std::string run_id;
    // Trusted configuration for the exec tool. Both lists default to
    // empty, which disables process execution at the Environment layer
    // (no executable is allowlisted and no environment variable is passed
    // to a child process). "exec" must additionally be permitted by
    // tool_allowlist; ToolPolicy and the executable allowlist are
    // separate controls and both must allow execution.
    std::vector<std::filesystem::path> executable_allowlist;
    std::vector<std::string> environment_variable_allowlist;
    ogk::tools::ExecToolConfig exec_config{};
};

[[nodiscard]] std::string generate_run_id();

class HarnessRunner final {
public:
    HarnessRunner(ogk::llm::LLMClient& llm_client, HarnessConfig config);

    [[nodiscard]] Trajectory run_task(const TaskDefinition& task);

    void set_run_id(std::string run_id);

    [[nodiscard]] bool has_explicit_run_id() const noexcept;

    [[nodiscard]] const std::optional<std::string>& run_id_override() const noexcept;

    [[nodiscard]] const std::string& model() const noexcept {
        return config_.model;
    }

    [[nodiscard]] const HarnessConfig& config() const noexcept {
        return config_;
    }

private:
    ogk::llm::LLMClient& llm_client_;
    HarnessConfig config_;
    std::optional<std::string> run_id_override_;
};

} // namespace ogk::harness
