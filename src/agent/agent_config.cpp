#include <ogk/agent/agent_config.hpp>

#include <stdexcept>

namespace ogk::agent {

bool validate_agent_config(const AgentConfig& config) {
    if (config.max_steps < 1) {
        return false;
    }

    if (config.context_warning_ratio <= 0.0 || config.context_warning_ratio > 1.0) {
        return false;
    }

    if (config.loop_config.generic_warning_threshold >= config.loop_config.generic_critical_threshold) {
        return false;
    }

    if (config.loop_config.ping_pong_warning_cycles >= config.loop_config.ping_pong_critical_cycles) {
        return false;
    }

    return true;
}

} // namespace ogk::agent