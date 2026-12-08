#pragma once

#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

namespace ogk::testing {

class TemporarySkillDirectory {
public:
    TemporarySkillDirectory()
    {
        const auto unique_part = std::chrono::steady_clock::now()
            .time_since_epoch()
            .count();
        path_ = std::filesystem::temp_directory_path() /
            ("ogk-skill-tests-" + std::to_string(unique_part));
        std::error_code error;
        if (!std::filesystem::create_directory(path_, error)) {
            throw std::runtime_error(
                "Unable to create temporary skill directory: " +
                error.message()
            );
        }
    }

    TemporarySkillDirectory(const TemporarySkillDirectory&) = delete;
    TemporarySkillDirectory& operator=(const TemporarySkillDirectory&) = delete;

    ~TemporarySkillDirectory()
    {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    const std::filesystem::path& path() const noexcept
    {
        return path_;
    }

    void write(
        const std::filesystem::path& filename,
        std::string_view contents
    ) const
    {
        std::ofstream output(path_ / filename, std::ios::binary);
        if (!output) {
            throw std::runtime_error("Unable to create temporary skill file");
        }
        output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        if (!output) {
            throw std::runtime_error("Unable to write temporary skill file");
        }
    }

private:
    std::filesystem::path path_;
};

} // namespace ogk::testing
