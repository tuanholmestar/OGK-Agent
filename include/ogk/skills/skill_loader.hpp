#pragma once

#include <ogk/skills/skill.hpp>

#include <filesystem>

namespace ogk::skills {

class SkillLoader {
public:
    explicit SkillLoader(
        std::filesystem::path skills_directory = "skills"
    );

    LoadReport load() const;

private:
    std::filesystem::path skills_directory_;
};

} // namespace ogk::skills
