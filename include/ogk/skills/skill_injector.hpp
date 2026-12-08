#pragma once

#include <ogk/skills/skill_selector.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace ogk::skills {

struct SkillInjectionResult {
    std::string content;
    std::vector<std::string> budget_excluded;
};

class SkillInjector {
public:
    static constexpr std::size_t default_budget_bytes = 16 * 1024;

    SkillInjectionResult inject(
        const std::vector<SkillMatch>& matches
    ) const;
};

} // namespace ogk::skills
