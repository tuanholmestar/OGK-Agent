#include <ogk/env/native_environment.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#ifndef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
#define SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE 0x2
#endif

namespace {

using ogk::env::EnvironmentError;
using ogk::env::EnvironmentErrorKind;
using ogk::env::NativeEnvironment;

int passed_tests = 0;
int failed_tests = 0;
int skipped_tests = 0;

class SkipTest final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

void check(bool condition, const std::string& message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void check_environment_error(
    const std::function<void()>& action,
    EnvironmentErrorKind expected_kind,
    const std::string& message
)
{
    try {
        action();
    }
    catch (const EnvironmentError& error) {
        if (error.kind() == expected_kind) {
            return;
        }
        throw std::runtime_error(message + " (unexpected error kind)");
    }

    throw std::runtime_error(message + " (no EnvironmentError was thrown)");
}

void run_test(const std::string& name, const std::function<void()>& test)
{
    std::cout << "[ RUN      ] " << name << '\n';
    try {
        test();
        ++passed_tests;
        std::cout << "[       OK ] " << name << '\n';
    }
    catch (const SkipTest& reason) {
        ++skipped_tests;
        std::cout << "[  SKIPPED ] " << name << ": " << reason.what() << '\n';
    }
    catch (const std::exception& error) {
        ++failed_tests;
        std::cout << "[  FAILED  ] " << name << ": " << error.what() << '\n';
    }
}

class TemporaryWorkspace {
public:
    TemporaryWorkspace()
    {
        const auto timestamp =
            std::chrono::steady_clock::now().time_since_epoch().count();
        root_ = std::filesystem::temp_directory_path() /
            ("ogk-native-environment-windows-" + std::to_string(timestamp));
        std::error_code error;
        if (!std::filesystem::create_directory(root_, error)) {
            throw std::runtime_error(
                "Unable to create temporary workspace: " + error.message()
            );
        }
    }

    ~TemporaryWorkspace()
    {
        std::error_code ignored;
        std::filesystem::remove_all(root_, ignored);
    }

    TemporaryWorkspace(const TemporaryWorkspace&) = delete;
    TemporaryWorkspace& operator=(const TemporaryWorkspace&) = delete;

    [[nodiscard]] const std::filesystem::path& root() const noexcept
    {
        return root_;
    }

private:
    std::filesystem::path root_;
};

void write_fixture_file(
    const std::filesystem::path& path,
    std::string_view contents
)
{
    std::ofstream output(path, std::ios::binary);
    check(static_cast<bool>(output), "Unable to create fixture file");
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    check(static_cast<bool>(output), "Unable to write fixture file");
}

std::string read_fixture_file(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    check(static_cast<bool>(input), "Unable to read fixture file");
    return std::string(
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()
    );
}

std::filesystem::path current_executable_path()
{
    std::wstring buffer(32768, L'\0');
    const DWORD length = ::GetModuleFileNameW(
        nullptr,
        buffer.data(),
        static_cast<DWORD>(buffer.size())
    );
    check(
        length > 0 && length < buffer.size(),
        "Unable to resolve the test executable path"
    );
    buffer.resize(length);
    return std::filesystem::canonical(std::filesystem::path(buffer));
}

void create_test_symlink(
    const std::filesystem::path& link,
    const std::filesystem::path& target,
    bool directory
)
{
    DWORD flags = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
    if (directory) {
        flags |= SYMBOLIC_LINK_FLAG_DIRECTORY;
    }
    if (::CreateSymbolicLinkW(link.c_str(), target.c_str(), flags)) {
        return;
    }

    const DWORD error = ::GetLastError();
    if (
        error == ERROR_PRIVILEGE_NOT_HELD ||
        error == ERROR_NOT_SUPPORTED ||
        error == ERROR_INVALID_PARAMETER
    ) {
        throw SkipTest("the host does not permit creating symbolic links");
    }
    throw std::runtime_error(
        "Unable to create symbolic link, Windows error " +
        std::to_string(error)
    );
}

void test_regular_file_operations()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {}, {});

    environment.write_text("new.txt", "first", false);
    check(
        environment.read_text("new.txt") == "first",
        "A file written through a handle should be readable"
    );
    check_environment_error(
        [&] { environment.write_text("new.txt", "second", false); },
        EnvironmentErrorKind::ExecutionFailed,
        "Exclusive creation should reject an existing file"
    );
    environment.write_text("new.txt", "replacement", true);
    check(
        read_fixture_file(fixture.root() / "new.txt") == "replacement",
        "overwrite=true should replace the existing contents"
    );
}

void test_rejects_empty_and_nul_paths()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {}, {});
    const std::string nul_path("name\0suffix", 11);

    check_environment_error(
        [&] { (void)environment.read_text(""); },
        EnvironmentErrorKind::InvalidArgument,
        "An empty path should be rejected"
    );
    check_environment_error(
        [&] { (void)environment.read_binary(nul_path); },
        EnvironmentErrorKind::InvalidArgument,
        "A path containing NUL should be rejected"
    );
    check_environment_error(
        [&] { environment.write_text(nul_path, "content", false); },
        EnvironmentErrorKind::InvalidArgument,
        "A write path containing NUL should be rejected"
    );
}

void test_rejects_missing_and_non_directory_workspace_roots()
{
    TemporaryWorkspace fixture;
    check_environment_error(
        [&] {
            NativeEnvironment missing(fixture.root() / "missing", {}, {});
            (void)missing;
        },
        EnvironmentErrorKind::NotFound,
        "A missing workspace root should be rejected"
    );

    const auto file_root = fixture.root() / "file-root";
    write_fixture_file(file_root, "not a directory");
    check_environment_error(
        [&] {
            NativeEnvironment not_directory(file_root, {}, {});
            (void)not_directory;
        },
        EnvironmentErrorKind::InvalidArgument,
        "A file cannot be used as the workspace root"
    );
}

void test_rejects_invalid_executable_allowlist_entries()
{
    TemporaryWorkspace fixture;
    const auto executable = current_executable_path();
    const auto noncanonical_executable =
        executable.parent_path() / "." / executable.filename();

    for (const auto& invalid : {
             std::filesystem::path(L"relative-executable"),
             fixture.root() / "missing-executable",
             noncanonical_executable
         }) {
        check_environment_error(
            [&] {
                NativeEnvironment environment(fixture.root(), {invalid}, {});
                (void)environment;
            },
            EnvironmentErrorKind::InvalidArgument,
            "An invalid executable allowlist entry should be rejected"
        );
    }
}

void test_rejects_reparse_points_without_following_them()
{
    TemporaryWorkspace fixture;
    const auto target_file = fixture.root() / "target.txt";
    const auto file_link = fixture.root() / "file-link.txt";
    const auto target_directory = fixture.root() / "target-directory";
    const auto directory_link = fixture.root() / "directory-link";
    write_fixture_file(target_file, "protected");
    std::error_code error;
    check(
        std::filesystem::create_directory(target_directory, error),
        "Unable to create target directory: " + error.message()
    );
    write_fixture_file(target_directory / "child.txt", "protected child");

    create_test_symlink(file_link, target_file, false);
    create_test_symlink(directory_link, target_directory, true);

    NativeEnvironment environment(fixture.root(), {}, {});
    check_environment_error(
        [&] { (void)environment.read_text("file-link.txt"); },
        EnvironmentErrorKind::PermissionDenied,
        "A final file reparse point should be rejected"
    );
    check_environment_error(
        [&] { environment.write_text("file-link.txt", "changed", true); },
        EnvironmentErrorKind::PermissionDenied,
        "A final file reparse point should not be overwritten"
    );
    check_environment_error(
        [&] { (void)environment.read_text("directory-link/child.txt"); },
        EnvironmentErrorKind::PermissionDenied,
        "An intermediate directory reparse point should be rejected"
    );
    check(
        read_fixture_file(target_file) == "protected",
        "Rejecting a reparse point must preserve its target"
    );
}

} // namespace

int main()
{
    run_test("regular file operations", test_regular_file_operations);
    run_test("rejects empty and NUL paths", test_rejects_empty_and_nul_paths);
    run_test(
        "rejects invalid workspace roots",
        test_rejects_missing_and_non_directory_workspace_roots
    );
    run_test(
        "rejects invalid executable allowlist entries",
        test_rejects_invalid_executable_allowlist_entries
    );
    run_test(
        "rejects reparse points",
        test_rejects_reparse_points_without_following_them
    );

    std::cout << "\n========== WINDOWS TEST SUMMARY ==========\n";
    std::cout << "Passed:  " << passed_tests << '\n';
    std::cout << "Skipped: " << skipped_tests << '\n';
    std::cout << "Failed:  " << failed_tests << '\n';
    std::cout << "==========================================\n";
    return failed_tests == 0 ? 0 : 1;
}
