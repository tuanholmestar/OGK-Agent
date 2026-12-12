#pragma once

#include <ogk/agent/agent_config.hpp>
#include <ogk/harness/task_definition.hpp>
#include <ogk/harness/trajectory.hpp>
#include <ogk/llm/llm_client.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace ogk::harness {

struct HarnessConfig {
    std::string model;
    std::filesystem::path workspace_root;
    std::filesystem::path skills_directory = "skills";
    ogk::agent::AgentConfig agent_config{};
    std::vector<std::string> tool_allowlist;
};

class HarnessRunner final {
public:
    HarnessRunner(ogk::llm::LLMClient& llm_client, HarnessConfig config);

    [[nodiscard]] Trajectory run_task(const TaskDefinition& task);

    [[nodiscard]] const std::string& model() const noexcept {
        return config_.model;
    }

private:
    ogk::llm::LLMClient& llm_client_;
    HarnessConfig config_;
};

} // namespace ogk::harness
