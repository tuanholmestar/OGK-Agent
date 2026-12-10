#include <ogk/tools/loop_detector.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <sstream>

namespace ogk::tools {

namespace {

std::string make_fingerprint(const ogk::llm::ToolCall& call) {
    std::ostringstream oss;
    oss << call.name << "|" << call.arguments.dump(-1, ' ', false, nlohmann::json::error_handler_t::strict);
    return oss.str();
}

bool is_ping_pong_cycle(const std::vector<std::string>& sequence, std::size_t cycle_length) {
    if (sequence.size() < 2 * cycle_length) {
        return false;
    }

    // Check that all elements in the cycle are distinct
    // (ping-pong requires alternating between different tools)
    for (std::size_t i = 0; i < cycle_length; ++i) {
        for (std::size_t j = i + 1; j < cycle_length; ++j) {
            if (sequence[sequence.size() - cycle_length + i] == sequence[sequence.size() - cycle_length + j]) {
                return false;
            }
        }
    }

    for (std::size_t i = 0; i < cycle_length; ++i) {
        if (sequence[sequence.size() - 2 * cycle_length + i] != sequence[sequence.size() - cycle_length + i]) {
            return false;
        }
    }
    return true;
}

} // namespace

LoopDetector::LoopDetector(const LoopDetectorConfig& config)
    : config_(config) {}

void LoopDetector::reset() {
    generic_counts_.clear();
    recent_sequence_.clear();
}

LoopSeverity LoopDetector::observe(const ogk::llm::ToolCall& call) {
    const std::string fingerprint = make_fingerprint(call);

    auto& record = generic_counts_[fingerprint];
    record.count++;

    LoopSeverity generic_severity = LoopSeverity::None;
    if (record.count >= config_.generic_critical_threshold) {
        generic_severity = LoopSeverity::Critical;
    } else if (record.count >= config_.generic_warning_threshold) {
        if (record.last_warning_count < config_.generic_warning_threshold) {
            record.last_warning_count = record.count;
        }
        generic_severity = LoopSeverity::Warning;
    }

    recent_sequence_.push_back(fingerprint);

    LoopSeverity ping_pong_severity = LoopSeverity::None;
    if (is_ping_pong_cycle(recent_sequence_, config_.ping_pong_critical_cycles)) {
        ping_pong_severity = LoopSeverity::Critical;
    } else if (is_ping_pong_cycle(recent_sequence_, config_.ping_pong_warning_cycles)) {
        ping_pong_severity = LoopSeverity::Warning;
    }

    if (generic_severity == LoopSeverity::Critical || ping_pong_severity == LoopSeverity::Critical) {
        return LoopSeverity::Critical;
    }
    if (generic_severity == LoopSeverity::Warning || ping_pong_severity == LoopSeverity::Warning) {
        return LoopSeverity::Warning;
    }
    return LoopSeverity::None;
}

} // namespace ogk::tools