#include <ogk/skills/skill_selector.hpp>

#include <algorithm>
#include <cstddef>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace ogk::skills {
namespace {

bool is_ascii_delimiter(unsigned char value) noexcept
{
    return value == '_' ||
        value == '-' ||
        value == ' ' ||
        (value >= '\t' && value <= '\r') ||
        (value >= '!' && value <= '/') ||
        (value >= ':' && value <= '@') ||
        (value >= '[' && value <= '`') ||
        (value >= '{' && value <= '~');
}

char lowercase_ascii(unsigned char value) noexcept
{
    if (value >= 'A' && value <= 'Z') {
        return static_cast<char>(value - 'A' + 'a');
    }
    return static_cast<char>(value);
}

std::vector<std::string> tokenize(std::string_view text)
{
    std::vector<std::string> tokens;
    std::string token;
    for (const char character : text) {
        const auto value = static_cast<unsigned char>(character);
        if (value < 0x80 && is_ascii_delimiter(value)) {
            if (!token.empty()) {
                tokens.push_back(std::move(token));
                token.clear();
            }
        }
        else {
            token.push_back(lowercase_ascii(value));
        }
    }
    if (!token.empty()) {
        tokens.push_back(std::move(token));
    }
    return tokens;
}

bool contains_phrase(
    const std::vector<std::string>& text,
    const std::vector<std::string>& phrase
)
{
    if (phrase.empty() || phrase.size() > text.size()) {
        return false;
    }
    return std::search(
        text.begin(),
        text.end(),
        phrase.begin(),
        phrase.end()
    ) != text.end();
}

bool contains_word(
    const std::vector<std::string>& text,
    const std::string& word
)
{
    return std::find(text.begin(), text.end(), word) != text.end();
}

} // namespace

std::vector<SkillMatch> SkillSelector::select(
    std::string_view task,
    const std::vector<Skill>& skills
) const
{
    const std::vector<std::string> task_tokens = tokenize(task);
    std::vector<SkillMatch> matches;

    for (const Skill& skill : skills) {
        std::set<std::vector<std::string>> counted_keywords;
        std::vector<std::vector<std::string>> matched_phrases;
        std::vector<std::string> single_words;
        std::size_t score = 0;

        for (const std::string& keyword : skill.keywords) {
            std::vector<std::string> tokens = tokenize(keyword);
            if (tokens.empty() ||
                !counted_keywords.insert(tokens).second) {
                continue;
            }

            if (tokens.size() == 1) {
                if (contains_word(task_tokens, tokens.front())) {
                    single_words.push_back(std::move(tokens.front()));
                }
            }
            else if (contains_phrase(task_tokens, tokens)) {
                score += 2;
                matched_phrases.push_back(std::move(tokens));
            }
        }

        for (const std::string& word : single_words) {
            const bool overlaps_matched_phrase = std::any_of(
                matched_phrases.begin(),
                matched_phrases.end(),
                [&word](const auto& phrase) {
                    return std::find(phrase.begin(), phrase.end(), word) !=
                        phrase.end();
                }
            );
            if (!overlaps_matched_phrase) {
                ++score;
            }
        }

        if (score >= 1) {
            matches.push_back({std::cref(skill), score});
        }
    }

    std::stable_sort(
        matches.begin(),
        matches.end(),
        [](const SkillMatch& left, const SkillMatch& right) {
            if (left.score != right.score) {
                return left.score > right.score;
            }
            return left.skill.get().name < right.skill.get().name;
        }
    );
    return matches;
}

} // namespace ogk::skills
