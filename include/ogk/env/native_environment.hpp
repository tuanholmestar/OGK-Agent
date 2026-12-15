#pragma once

#include <ogk/env/environment.hpp>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ogk::env {

class NativeEnvironment final : public Environment {
public:
    NativeEnvironment(
        std::filesystem::path workspace_root,
        std::vector<std::filesystem::path> executable_allowlist,
        std::vector<std::string> environment_variable_allowlist
    );

    ~NativeEnvironment() override;

    NativeEnvironment(const NativeEnvironment&) = delete;
    NativeEnvironment& operator=(const NativeEnvironment&) = delete;

    [[nodiscard]] std::string read_text(std::string_view path) override;

    void write_text(
        std::string_view path,
        std::string_view content,
        bool overwrite
    ) override;

    [[nodiscard]] std::vector<std::byte> read_binary(
        std::string_view path
    ) override;

    [[nodiscard]] ProcessResult run_process(
        const ProcessRequest& request
    ) override;

private:
#if defined(__linux__)
    [[nodiscard]] ProcessResult run_process_linux(
        const ProcessRequest& request,
        const std::filesystem::path& workspace_root,
        const std::vector<std::filesystem::path>& executable_allowlist,
        const std::vector<std::string>& environment_variable_allowlist
    ) const;
#elif defined(_WIN32)
    [[nodiscard]] ProcessResult run_process_windows(
        const ProcessRequest& request,
        const std::filesystem::path& workspace_root,
        const std::vector<std::filesystem::path>& executable_allowlist,
        const std::vector<std::string>& environment_variable_allowlist
    ) const;
#endif

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ogk::env
