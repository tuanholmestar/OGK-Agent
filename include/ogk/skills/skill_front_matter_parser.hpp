#pragma once

#include <ogk/skills/skill.hpp>

#include <stdexcept>
#include <string_view>

namespace ogk::skills {

class SkillParseError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class SkillFrontMatterParser {
public:
    Skill parse(std::string_view markdown) const;
};

} // namespace ogk::skills
