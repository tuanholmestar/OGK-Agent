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

bool is_ping_pong_cycle(const std::vector<std::string>& sequence, std::size_t num_cycles) {
    // Ping-pong pattern is always 2 elements alternating (A,B,A,B,...)
    // num_cycles is the number of 2-element cycles
    // For warning: num_cycles=2 -> check last 4 elements (A,B,A,B)
    // For critical: num_cycles=3 -> check last 6 elements (A,B,A,B,A,B)
    const std::size_t pattern_length = 2;
    const std::size_t required_length = num_cycles * pattern_length;

    if (sequence.size() < required_length) {
        return false;
    }

    // Check that the two elements in the base pattern are distinct
    const std::string& first = sequence[sequence.size() - required_length];
    const std::string& second = sequence[sequence.size() - required_length + 1];
    if (first == second) {
        return false; // Not alternating if the two elements are the same
    }

    // Check that the pattern repeats correctly
    for (std::size_t cycle = 0; cycle < num_cycles; ++cycle) {
        const std::size_t base = sequence.size() - required_length + cycle * pattern_length;
        if (sequence[base] != first || sequence[base + 1] != second) {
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