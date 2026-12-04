#include <ogk/skills/skill_front_matter_parser.hpp>

#include <cstddef>
#include <string>
#include <string_view>

namespace ogk::skills {
namespace {

std::string_view trim_ascii(std::string_view value) noexcept
{
    while (!value.empty() &&
           (value.front() == ' ' || value.front() == '\t')) {
        value.remove_prefix(1);
    }
    while (!value.empty() &&
           (value.back() == ' ' || value.back() == '\t')) {
        value.remove_suffix(1);
    }
    return value;
}

[[noreturn]] void parse_error(std::size_t line, std::string message)
{
    throw SkillParseError(
        "Front Matter line " + std::to_string(line) + ": " + message
    );
}

std::string parse_scalar(
    std::string_view value,
    std::size_t line,
    std::string_view field
)
{
    value = trim_ascii(value);
    if (value.empty()) {
        parse_error(line, std::string(field) + " must not be empty");
    }

    if (value.front() == '\'' || value.front() == '"') {
        const char quote = value.front();
        if (value.size() < 2 ||
            value.back() != quote ||
            value.substr(1, value.size() - 2).find(quote) !=
                std::string_view::npos ||
            value.substr(1, value.size() - 2).find('\\') !=
                std::string_view::npos) {
            parse_error(line, "unsupported quoted scalar");
        }
        value = value.substr(1, value.size() - 2);
        if (value.empty()) {
            parse_error(line, std::string(field) + " must not be empty");
        }
        return std::string(value);
    }

    if (value.front() == '|' ||
        value.front() == '>' ||
        value.front() == '&' ||
        value.front() == '*' ||
        value.front() == '!' ||
        value.front() == '[' ||
        value.front() == '{') {
        parse_error(line, "unsupported YAML scalar syntax");
    }
    return std::string(value);
}

} // namespace

Skill SkillFrontMatterParser::parse(std::string_view markdown) const
{
    const std::size_t opening_end = markdown.find('\n');
    if (opening_end == std::string_view::npos) {
        throw SkillParseError(
            "Missing opening or closing Front Matter delimiter"
        );
    }

    std::string_view opening = markdown.substr(0, opening_end);
    if (!opening.empty() && opening.back() == '\r') {
        opening.remove_suffix(1);
    }
    if (opening != "---") {
        throw SkillParseError("Front Matter must begin with ---");
    }

    Skill skill;
    bool has_name = false;
    bool has_description = false;
    bool has_keywords = false;
    bool reading_keywords = false;
    bool closed = false;
    std::size_t line_number = 2;
    std::size_t content_offset = markdown.size();
    std::size_t offset = opening_end + 1;

    while (offset <= markdown.size()) {
        const std::size_t line_end = markdown.find('\n', offset);
        const std::size_t line_size = line_end == std::string_view::npos
            ? markdown.size() - offset
            : line_end - offset;
        std::string_view line = markdown.substr(offset, line_size);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }

        if (trim_ascii(line) == "---") {
            closed = true;
            content_offset = line_end == std::string_view::npos
                ? markdown.size()
                : line_end + 1;
            break;
        }

        if (!trim_ascii(line).empty()) {
            std::size_t indentation = 0;
            while (indentation < line.size() &&
                   (line[indentation] == ' ' || line[indentation] == '\t')) {
                if (line[indentation] == '\t') {
                    parse_error(
                        line_number,
                        "tabs are not supported for indentation"
                    );
                }
                ++indentation;
            }

            const std::string_view entry = line.substr(indentation);
            if (entry.starts_with("-")) {
                if (!reading_keywords ||
                    (indentation != 0 && indentation != 2) ||
                    entry.size() < 2 ||
                    entry[1] != ' ') {
                    parse_error(line_number, "unexpected or malformed list item");
                }
                skill.keywords.push_back(
                    parse_scalar(entry.substr(2), line_number, "keyword")
                );
            }
            else {
                if (indentation != 0) {
                    parse_error(line_number, "nested metadata is not supported");
                }
                const std::size_t colon = entry.find(':');
                if (colon == std::string_view::npos) {
                    parse_error(line_number, "expected a metadata key and value");
                }

                const std::string_view key = trim_ascii(entry.substr(0, colon));
                const std::string_view value = entry.substr(colon + 1);
                reading_keywords = false;

                if (key == "name") {
                    if (has_name) {
                        parse_error(line_number, "duplicate name field");
                    }
                    skill.name = parse_scalar(value, line_number, "name");
                    has_name = true;
                }
                else if (key == "description") {
                    if (has_description) {
                        parse_error(line_number, "duplicate description field");
                    }
                    skill.description =
                        parse_scalar(value, line_number, "description");
                    has_description = true;
                }
                else if (key == "keywords") {
                    if (has_keywords) {
                        parse_error(line_number, "duplicate keywords field");
                    }
                    if (!trim_ascii(value).empty()) {
                        parse_error(
                            line_number,
                            "keywords must use a list of - item entries"
                        );
                    }
                    has_keywords = true;
                    reading_keywords = true;
                }
                else {
                    parse_error(line_number, "unknown metadata field");
                }
            }
        }

        if (line_end == std::string_view::npos) {
            break;
        }
        offset = line_end + 1;
        ++line_number;
    }

    if (!closed) {
        throw SkillParseError(
            "Front Matter is missing its closing --- delimiter"
        );
    }
    if (!has_name) {
        throw SkillParseError("Missing required metadata field: name");
    }
    if (!has_description) {
        throw SkillParseError("Missing required metadata field: description");
    }
    if (!has_keywords) {
        throw SkillParseError("Missing required metadata field: keywords");
    }

    skill.content = std::string(markdown.substr(content_offset));
    return skill;
}

} // namespace ogk::skills
