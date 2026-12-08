#include <ogk/skills/skill_injector.hpp>

#include <algorithm>
#include <string_view>
#include <vector>

namespace ogk::skills {

SkillInjectionResult SkillInjector::inject(
    const std::vector<SkillMatch>& matches
) const
{
    constexpr std::string_view separator = "\n\n";
    std::vector<SkillMatch> ordered = matches;
    std::stable_sort(
        ordered.begin(),
        ordered.end(),
        [](const SkillMatch& left, const SkillMatch& right) {
            if (left.score != right.score) {
                return left.score > right.score;
            }
            return left.skill.get().name < right.skill.get().name;
        }
    );

    SkillInjectionResult result;
    bool has_injected_skill = false;
    for (const SkillMatch& match : ordered) {
        const Skill& skill = match.skill.get();
        const std::size_t remaining =
            default_budget_bytes - result.content.size();
        const std::size_t separator_size =
            has_injected_skill ? separator.size() : 0;
        if (separator_size > remaining ||
            skill.content.size() > remaining - separator_size) {
            result.budget_excluded.push_back(skill.name);
            continue;
        }

        if (has_injected_skill) {
            result.content.append(separator);
        }
        result.content.append(skill.content);
        has_injected_skill = true;
    }

    return result;
}

} // namespace ogk::skills
