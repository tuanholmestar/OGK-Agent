#include <ogk/skills/skill_loader.hpp>

#include <ogk/skills/skill_front_matter_parser.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace ogk::skills {

SkillLoader::SkillLoader(std::filesystem::path skills_directory)
    : skills_directory_(std::move(skills_directory))
{}

LoadReport SkillLoader::load() const
{
    LoadReport report;
    std::vector<std::filesystem::path> files;
    std::error_code error;
    std::filesystem::directory_iterator iterator(skills_directory_, error);
    const std::filesystem::directory_iterator end;
    if (error) {
        report.errors.push_back({
            skills_directory_,
            "Unable to scan skills directory: " + error.message()
        });
        return report;
    }

    while (iterator != end) {
        const std::filesystem::path path = iterator->path();
        std::error_code status_error;
        if (iterator->is_regular_file(status_error)) {
            if (path.extension() == ".md") {
                files.push_back(path);
            }
        }
        else if (status_error) {
            report.errors.push_back({
                path,
                "Unable to inspect skill file: " + status_error.message()
            });
        }

        iterator.increment(error);
        if (error) {
            report.errors.push_back({
                skills_directory_,
                "Unable to continue scanning skills directory: " +
                    error.message()
            });
            break;
        }
    }

    std::sort(
        files.begin(),
        files.end(),
        [](const auto& left, const auto& right) {
            return left.generic_string() < right.generic_string();
        }
    );

    if (files.empty() && report.errors.empty()) {
        report.warnings.push_back({
            skills_directory_,
            "No Markdown skill files were found"
        });
        return report;
    }

    SkillFrontMatterParser parser;
    std::set<std::string> loaded_names;
    for (const auto& path : files) {
        std::ifstream input(path, std::ios::binary);
        if (!input) {
            report.errors.push_back({path, "Unable to read skill file"});
            continue;
        }

        const std::string source{
            std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>()
        };
        if (input.bad()) {
            report.errors.push_back({path, "Unable to read complete skill file"});
            continue;
        }

        try {
            Skill skill = parser.parse(source);
            if (!loaded_names.insert(skill.name).second) {
                report.errors.push_back({
                    path,
                    "Duplicate skill name: " + skill.name
                });
                continue;
            }
            report.skills.push_back(std::move(skill));
        }
        catch (const SkillParseError& parse_error) {
            report.errors.push_back({path, parse_error.what()});
        }
    }

    return report;
}

} // namespace ogk::skills
