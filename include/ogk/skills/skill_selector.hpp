#pragma once

#include <ogk/skills/skill.hpp>

#include <cstddef>
#include <functional>
#include <string_view>
#include <vector>

namespace ogk::skills {

struct SkillMatch {
    std::reference_wrapper<const Skill> skill;
    std::size_t score;
};

class SkillSelector {
public:
    std::vector<SkillMatch> select(
        std::string_view task,
        const std::vector<Skill>& skills
    ) const;
};

} // namespace ogk::skills
