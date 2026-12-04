#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace ogk::skills {

struct Skill {
    std::string name;
    std::string description;
    std::vector<std::string> keywords;
    std::string content;
};

struct LoadIssue {
    std::filesystem::path path;
    std::string reason;
};

struct LoadReport {
    std::vector<Skill> skills;
    std::vector<LoadIssue> errors;
    std::vector<LoadIssue> warnings;
};

} // namespace ogk::skills
