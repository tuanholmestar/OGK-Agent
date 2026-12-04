#pragma once

#include <ogk/infrastructure/memory_store.hpp>
#include <ogk/tools/tool.hpp>

namespace ogk::tools {

class MemorySaveTool final : public Tool {
public:
    explicit MemorySaveTool(infrastructure::MemoryStore& store) noexcept;

    std::string_view name() const noexcept override;
    std::string description() const override;
    nlohmann::json parameters() const override;
    ToolResult execute(const nlohmann::json& arguments) override;

private:
    infrastructure::MemoryStore& store_;
};

class MemorySearchTool final : public Tool {
public:
    explicit MemorySearchTool(infrastructure::MemoryStore& store) noexcept;

    std::string_view name() const noexcept override;
    std::string description() const override;
    nlohmann::json parameters() const override;
    ToolResult execute(const nlohmann::json& arguments) override;

private:
    infrastructure::MemoryStore& store_;
};

} // namespace ogk::tools
