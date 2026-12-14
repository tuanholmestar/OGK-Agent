#pragma once

#include <ogk/env/environment.hpp>
#include <ogk/tools/tool.hpp>

#include <chrono>
#include <cstddef>

namespace ogk::tools {

// Trusted execution configuration for ExecTool. These values come from the
// composition root, never from Tool arguments supplied by the LLM.
// Bounds mirror the existing Environment contract: timeout must be in
// (0, 60s] and each output limit must not exceed 1 MiB. A zero output
// limit is permitted and means "stop the process on the first output byte".
struct ExecToolConfig {
    std::chrono::milliseconds timeout{std::chrono::milliseconds{10000}};
    std::size_t stdout_limit_bytes = 1024U * 1024U;
    std::size_t stderr_limit_bytes = 1024U * 1024U;
};

// Runs one executable through Environment::run_process with a separate
// argument vector. This is executable invocation with stdout/stderr
// capture, not a shell: no shell string, expansion, pipeline, redirection,
// or command substitution is involved, and the caller cannot choose a
// working directory (the Environment workspace root is used).
//
// Approved input limits (D03, measured in bytes): executable path
// <= 4 KiB, each argument <= 16 KiB, total arguments <= 64 KiB, and at
// most 64 arguments. Violations are rejected before the Environment is
// called. Success data reports captured output byte counts (what the
// Environment returned), not totals the process may have produced
// beyond the configured output limits.
//
// Security boundaries stay separate:
// - ToolPolicy (in ToolRegistry) decides whether "exec" may be called.
// - The Environment's configured executable allowlist decides which
//   executable may run; ExecTool keeps no allowlist of its own.
// - The Environment enforces timeout/output limits and process cleanup.
//
// The workspace root is a working directory, not a sandbox: a child
// process runs with the privileges of this process.
//
// Throws ToolConfigError when the trusted configuration is out of bounds.
class ExecTool final : public Tool {
public:
    explicit ExecTool(
        env::Environment& environment,
        ExecToolConfig config = {}
    );

    std::string_view name() const noexcept override;
    std::string description() const override;
    nlohmann::json parameters() const override;
    ToolResult execute(const nlohmann::json& arguments) override;

private:
    env::Environment& environment_;
    ExecToolConfig config_;
};

} // namespace ogk::tools
