#pragma once

#include <ogk/llm/tool_call.hpp>

#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

namespace ogk::tools {

enum class LoopSeverity {
    None,
    Warning,
    Critical
};

struct LoopDetectorConfig {
    std::size_t generic_warning_threshold = 3;
    std::size_t generic_critical_threshold = 5;

    std::size_t ping_pong_warning_cycles = 2;
    std::size_t ping_pong_critical_cycles = 3;
};

class LoopDetector {
public:
    explicit LoopDetector(const LoopDetectorConfig& config = {});

    void reset();

    LoopSeverity observe(const ogk::llm::ToolCall& call);

private:
    LoopDetectorConfig config_;

    struct CallRecord {
        std::size_t count = 0;
        std::size_t last_warning_count = 0;
    };

    std::unordered_map<std::string, CallRecord> generic_counts_;
    std::vector<std::string> recent_sequence_;
};

} // namespace ogk::tools