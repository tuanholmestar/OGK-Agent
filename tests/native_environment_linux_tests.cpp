#include <ogk/env/native_environment.hpp>
#include <ogk/tools/exec_tool.hpp>
#include <ogk/tools/read_file_tool.hpp>

#include <chrono>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <sys/types.h>
#include <unistd.h>

namespace {

using namespace std::chrono_literals;
using ogk::env::EnvironmentError;
using ogk::env::EnvironmentErrorKind;
using ogk::env::NativeEnvironment;
using ogk::env::ProcessRequest;
using ogk::env::ProcessResult;
using ogk::env::ProcessStopReason;
using ogk::tools::ExecTool;
using ogk::tools::ExecToolConfig;
using ogk::tools::ErrorCode;
using ogk::tools::ReadFileTool;
using ogk::tools::ToolResult;

std::filesystem::path test_executable;
int total_tests = 0;
int failed_tests = 0;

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
        throw std::runtime_error(message + " (unexpected EnvironmentErrorKind)");
    }

    throw std::runtime_error(message + " (no EnvironmentError was thrown)");
}

void run_test(const std::string& name, const std::function<void()>& test)
{
    ++total_tests;
    std::cout << "[ RUN      ] " << name << '\n';
    try {
        test();
        std::cout << "[       OK ] " << name << '\n';
    }
    catch (const std::exception& error) {
        ++failed_tests;
        std::cout << "[  FAILED  ] " << name << '\n';
        std::cout << "             " << error.what() << '\n';
    }
}

class TemporaryWorkspace {
public:
    TemporaryWorkspace()
    {
        const auto timestamp =
            std::chrono::steady_clock::now().time_since_epoch().count();
        const auto temporary_directory = std::filesystem::temp_directory_path();

        for (std::size_t attempt = 0; attempt < 100; ++attempt) {
            base_ = temporary_directory /
                ("ogk-native-environment-" + std::to_string(timestamp) +
                 "-" + std::to_string(attempt));
            std::error_code error;
            if (std::filesystem::create_directory(base_, error)) {
                break;
            }
            if (error && error != std::errc::file_exists) {
                throw std::runtime_error(
                    "Unable to create temporary fixture: " + error.message()
                );
            }
            base_.clear();
        }
        if (base_.empty()) {
            throw std::runtime_error(
                "Unable to reserve a unique temporary fixture directory"
            );
        }

        workspace_ = base_ / "workspace";
        std::error_code error;
        if (!std::filesystem::create_directory(workspace_, error)) {
            std::filesystem::remove_all(base_);
            throw std::runtime_error(
                "Unable to create temporary workspace: " + error.message()
            );
        }
    }

    ~TemporaryWorkspace()
    {
        std::error_code ignored;
        std::filesystem::remove_all(base_, ignored);
    }

    TemporaryWorkspace(const TemporaryWorkspace&) = delete;
    TemporaryWorkspace& operator=(const TemporaryWorkspace&) = delete;

    [[nodiscard]] const std::filesystem::path& base() const noexcept
    {
        return base_;
    }

    [[nodiscard]] const std::filesystem::path& root() const noexcept
    {
        return workspace_;
    }

private:
    std::filesystem::path base_;
    std::filesystem::path workspace_;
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

void write_fixture_file(
    const std::filesystem::path& path,
    const std::vector<std::byte>& contents
)
{
    std::ofstream output(path, std::ios::binary);
    check(static_cast<bool>(output), "Unable to create binary fixture file");
    for (const std::byte value : contents) {
        output.put(static_cast<char>(std::to_integer<unsigned char>(value)));
    }
    check(static_cast<bool>(output), "Unable to write binary fixture file");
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

std::string bytes_as_string(const std::vector<std::byte>& bytes)
{
    std::string result;
    result.reserve(bytes.size());
    for (const std::byte value : bytes) {
        result.push_back(static_cast<char>(std::to_integer<unsigned char>(value)));
    }
    return result;
}

ProcessResult run_child(
    NativeEnvironment& environment,
    std::vector<std::string> arguments,
    std::chrono::milliseconds timeout = 2s,
    std::size_t stdout_limit = 1024,
    std::size_t stderr_limit = 1024
)
{
    return environment.run_process(ProcessRequest{
        test_executable.string(),
        std::move(arguments),
        timeout,
        stdout_limit,
        stderr_limit
    });
}

int child_main(int argc, char* argv[])
{
    if (argc < 2) {
        return 2;
    }

    const std::string_view mode(argv[1]);
    if (mode == "--child-streams") {
        std::cout << "stdout-exact";
        std::cerr << "stderr-exact";
        std::cout.flush();
        std::cerr.flush();
        return 0;
    }
    if (mode == "--child-echo-argument" && argc == 3) {
        std::cout.write(argv[2], static_cast<std::streamsize>(std::char_traits<char>::length(argv[2])));
        std::cout.flush();
        return 0;
    }
    if (mode == "--child-exit" && argc == 3) {
        return std::atoi(argv[2]);
    }
    if (mode == "--child-sleep") {
        std::this_thread::sleep_for(5s);
        return 0;
    }
    if (mode == "--child-sleep-ms" && argc == 3) {
        std::this_thread::sleep_for(
            std::chrono::milliseconds(std::stoi(argv[2]))
        );
        return 0;
    }
    if (mode == "--child-current-directory") {
        std::cout << std::filesystem::current_path().string();
        std::cout.flush();
        return 0;
    }
    if (mode == "--child-spawn-descendant") {
        const pid_t descendant = ::fork();
        if (descendant < 0) {
            return 3;
        }
        if (descendant == 0) {
            std::signal(SIGTERM, SIG_IGN);
            const std::string pid = std::to_string(::getpid()) + "\n";
            (void)::write(STDOUT_FILENO, pid.data(), pid.size());
            while (true) {
                (void)::pause();
            }
        }
        std::this_thread::sleep_for(5s);
        return 0;
    }
    if (mode == "--child-large-stdout") {
        const std::string output(2 * 1024 * 1024, 'o');
        std::cout.write(output.data(), static_cast<std::streamsize>(output.size()));
        std::cout.flush();
        return 0;
    }
    if (mode == "--child-large-stdout-after-stderr") {
        std::cerr << "stderr-before-limit";
        std::cerr.flush();
        const std::string output(2 * 1024 * 1024, 'o');
        std::cout.write(output.data(), static_cast<std::streamsize>(output.size()));
        std::cout.flush();
        return 0;
    }
    if (mode == "--child-large-stderr-after-stdout") {
        std::cout << "stdout-before-limit";
        std::cout.flush();
        const std::string output(2 * 1024 * 1024, 'e');
        std::cerr.write(output.data(), static_cast<std::streamsize>(output.size()));
        std::cerr.flush();
        return 0;
    }
    if (mode == "--child-signal") {
        std::raise(SIGTERM);
        return 0;
    }
    if (mode == "--child-environment" && argc == 3) {
        const char* value = std::getenv(argv[2]);
        std::cout << (value == nullptr ? "<missing>" : value);
        std::cout.flush();
        return 0;
    }
    if (mode == "--child-invalid-utf8") {
        const unsigned char invalid = 0xFF;
        (void)::write(STDOUT_FILENO, &invalid, 1);
        (void)::write(STDERR_FILENO, "stderr-valid", 12);
        return 0;
    }
    return 2;
}

void test_reads_text_file()
{
    TemporaryWorkspace fixture;
    write_fixture_file(fixture.root() / "note.txt", "text content");
    NativeEnvironment environment(fixture.root(), {}, {});

    check(
        environment.read_text("note.txt") == "text content",
        "read_text should return the complete UTF-8 file content"
    );
}

void test_read_file_tool_uses_native_environment()
{
    TemporaryWorkspace fixture;
    write_fixture_file(fixture.root() / "note.txt", "native tool content");
    NativeEnvironment environment(fixture.root(), {}, {});
    ReadFileTool tool(environment);

    const auto result = tool.execute({{"path", "note.txt"}});
    check(
        result.success() &&
            result.data() == nlohmann::json{{"content", "native tool content"}},
        "ReadFileTool should use NativeEnvironment for real workspace reads"
    );
}

void test_missing_text_file_reports_not_found()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {}, {});

    check_environment_error(
        [&] { (void)environment.read_text("missing.txt"); },
        EnvironmentErrorKind::NotFound,
        "A missing file should report NotFound"
    );
}

void test_reads_binary_bytes_unchanged()
{
    TemporaryWorkspace fixture;
    const std::vector<std::byte> expected{
        std::byte{0x00}, std::byte{0x41}, std::byte{0xFF}, std::byte{0x7F}
    };
    write_fixture_file(fixture.root() / "binary.dat", expected);
    NativeEnvironment environment(fixture.root(), {}, {});

    check(
        environment.read_binary("binary.dat") == expected,
        "read_binary should preserve every byte"
    );
}

void test_writes_new_file()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {}, {});

    environment.write_text("new.txt", "new content", false);
    check(
        read_fixture_file(fixture.root() / "new.txt") == "new content",
        "write_text should create a new file with the exact contents"
    );
}

void test_rejects_overwrite_when_disabled()
{
    TemporaryWorkspace fixture;
    write_fixture_file(fixture.root() / "existing.txt", "original");
    NativeEnvironment environment(fixture.root(), {}, {});

    check_environment_error(
        [&] { environment.write_text("existing.txt", "replacement", false); },
        EnvironmentErrorKind::ExecutionFailed,
        "overwrite=false should reject an existing file"
    );
    check(
        read_fixture_file(fixture.root() / "existing.txt") == "original",
        "A rejected overwrite must preserve the original file"
    );
}

void test_overwrites_file_when_enabled()
{
    TemporaryWorkspace fixture;
    write_fixture_file(fixture.root() / "existing.txt", "original");
    NativeEnvironment environment(fixture.root(), {}, {});

    environment.write_text("existing.txt", "replacement", true);
    check(
        read_fixture_file(fixture.root() / "existing.txt") == "replacement",
        "overwrite=true should replace the complete file contents"
    );
}

void test_does_not_create_missing_parent_directory()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {}, {});

    check_environment_error(
        [&] {
            environment.write_text("missing-parent/file.txt", "content", false);
        },
        EnvironmentErrorKind::NotFound,
        "A missing parent directory should not be created"
    );
    check(
        !std::filesystem::exists(fixture.root() / "missing-parent"),
        "write_text must not create the missing parent directory"
    );
}

void test_invalid_utf8_fails_without_returning_text()
{
    TemporaryWorkspace fixture;
    write_fixture_file(
        fixture.root() / "invalid-utf8.txt",
        std::vector<std::byte>{
            std::byte{0x41}, std::byte{0xFF}, std::byte{0x42}
        }
    );
    NativeEnvironment environment(fixture.root(), {}, {});

    check_environment_error(
        [&] { (void)environment.read_text("invalid-utf8.txt"); },
        EnvironmentErrorKind::ExecutionFailed,
        "Invalid UTF-8 should fail rather than return partial text"
    );
}

void test_rejects_absolute_paths()
{
    TemporaryWorkspace fixture;
    const auto outside_file = fixture.base() / "outside.txt";
    write_fixture_file(outside_file, "protected");
    NativeEnvironment environment(fixture.root(), {}, {});

    check_environment_error(
        [&] { (void)environment.read_text(outside_file.string()); },
        EnvironmentErrorKind::InvalidArgument,
        "An absolute file path should be rejected"
    );
    check_environment_error(
        [&] { environment.write_text(outside_file.string(), "changed", true); },
        EnvironmentErrorKind::InvalidArgument,
        "An absolute write path should be rejected"
    );
    check(
        read_fixture_file(outside_file) == "protected",
        "An absolute write path must not modify the outside file"
    );
}

void test_rejects_parent_directory_traversal()
{
    TemporaryWorkspace fixture;
    const auto outside_file = fixture.base() / "outside.txt";
    write_fixture_file(outside_file, "protected");
    NativeEnvironment environment(fixture.root(), {}, {});

    check_environment_error(
        [&] { (void)environment.read_text("../outside.txt"); },
        EnvironmentErrorKind::PermissionDenied,
        "A path containing .. should be rejected"
    );
    check_environment_error(
        [&] { environment.write_text("../outside.txt", "changed", true); },
        EnvironmentErrorKind::PermissionDenied,
        "A write path containing .. should be rejected"
    );
    check(
        read_fixture_file(outside_file) == "protected",
        "A traversal write must not modify the outside file"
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
        "An empty read path should be rejected"
    );
    check_environment_error(
        [&] { (void)environment.read_binary(nul_path); },
        EnvironmentErrorKind::InvalidArgument,
        "A binary read path containing NUL should be rejected"
    );
    check_environment_error(
        [&] { environment.write_text(nul_path, "content", false); },
        EnvironmentErrorKind::InvalidArgument,
        "A write path containing NUL should be rejected"
    );
}

void test_rejects_invalid_workspace_roots()
{
    TemporaryWorkspace fixture;
    check_environment_error(
        [&] {
            NativeEnvironment missing(
                fixture.root() / "missing-workspace",
                {},
                {}
            );
            (void)missing;
        },
        EnvironmentErrorKind::NotFound,
        "A nonexistent workspace root should be rejected"
    );

    const auto file_root = fixture.root() / "not-a-directory";
    write_fixture_file(file_root, "file");
    check_environment_error(
        [&] {
            NativeEnvironment not_directory(file_root, {}, {});
            (void)not_directory;
        },
        EnvironmentErrorKind::InvalidArgument,
        "A regular file cannot be used as the workspace root"
    );
}

void test_canonicalizes_workspace_root()
{
    TemporaryWorkspace fixture;
    write_fixture_file(fixture.root() / "note.txt", "canonical target");
    const auto root_alias = fixture.base() / "workspace-alias";
    std::error_code error;
    std::filesystem::create_directory_symlink(
        fixture.root(),
        root_alias,
        error
    );
    check(!error, "Unable to create workspace-root symlink: " + error.message());

    NativeEnvironment environment(root_alias, {}, {});
    check(
        environment.read_text("note.txt") == "canonical target",
        "A symlinked root should resolve to its canonical directory"
    );
}

void test_rejects_symlink_to_workspace_file()
{
    TemporaryWorkspace fixture;
    write_fixture_file(fixture.root() / "target.txt", "inside");
    std::error_code error;
    std::filesystem::create_symlink(
        fixture.root() / "target.txt",
        fixture.root() / "alias.txt",
        error
    );
    check(!error, "Unable to create the in-workspace symlink: " + error.message());
    NativeEnvironment environment(fixture.root(), {}, {});

    check_environment_error(
        [&] { (void)environment.read_text("alias.txt"); },
        EnvironmentErrorKind::PermissionDenied,
        "A symlink should be rejected even when it points inside the workspace"
    );
}

void test_rejects_symlink_to_outside_workspace()
{
    TemporaryWorkspace fixture;
    const auto outside_file = fixture.base() / "outside.txt";
    write_fixture_file(outside_file, "protected");
    std::error_code error;
    std::filesystem::create_symlink(
        outside_file,
        fixture.root() / "escape.txt",
        error
    );
    check(!error, "Unable to create the outside symlink: " + error.message());
    NativeEnvironment environment(fixture.root(), {}, {});

    check_environment_error(
        [&] { (void)environment.read_text("escape.txt"); },
        EnvironmentErrorKind::PermissionDenied,
        "A symlink to an outside file should be rejected"
    );
    check_environment_error(
        [&] { environment.write_text("escape.txt", "changed", true); },
        EnvironmentErrorKind::PermissionDenied,
        "A write through an outside symlink should be rejected"
    );
    check(
        read_fixture_file(outside_file) == "protected",
        "A rejected symlink write must not modify the outside file"
    );
}

void test_rejects_intermediate_symlink_on_read()
{
    TemporaryWorkspace fixture;
    const auto outside_directory = fixture.base() / "outside-directory";
    std::error_code error;
    check(
        std::filesystem::create_directory(outside_directory, error),
        "Unable to create the outside directory: " + error.message()
    );
    write_fixture_file(outside_directory / "file.txt", "protected");
    std::filesystem::create_directory_symlink(
        outside_directory,
        fixture.root() / "linked-directory",
        error
    );
    check(!error, "Unable to create the directory symlink: " + error.message());
    NativeEnvironment environment(fixture.root(), {}, {});

    check_environment_error(
        [&] { (void)environment.read_text("linked-directory/file.txt"); },
        EnvironmentErrorKind::PermissionDenied,
        "Reading through an intermediate symlink should be rejected"
    );
}

void test_rejects_intermediate_symlink_on_write()
{
    TemporaryWorkspace fixture;
    const auto outside_directory = fixture.base() / "outside-directory";
    std::error_code error;
    check(
        std::filesystem::create_directory(outside_directory, error),
        "Unable to create the outside directory: " + error.message()
    );
    const auto outside_file = outside_directory / "file.txt";
    write_fixture_file(outside_file, "protected");
    std::filesystem::create_directory_symlink(
        outside_directory,
        fixture.root() / "linked-directory",
        error
    );
    check(!error, "Unable to create the directory symlink: " + error.message());
    NativeEnvironment environment(fixture.root(), {}, {});

    check_environment_error(
        [&] {
            environment.write_text(
                "linked-directory/file.txt",
                "changed",
                true
            );
        },
        EnvironmentErrorKind::PermissionDenied,
        "Writing through an intermediate symlink should be rejected"
    );
    check(
        read_fixture_file(outside_file) == "protected",
        "A rejected write must not create or modify the outside file"
    );
}

void test_rejects_regular_file_as_intermediate_directory()
{
    TemporaryWorkspace fixture;
    const auto intermediate_file = fixture.root() / "regular-file";
    write_fixture_file(intermediate_file, "protected");
    NativeEnvironment environment(fixture.root(), {}, {});

    check_environment_error(
        [&] { (void)environment.read_text("regular-file/child.txt"); },
        EnvironmentErrorKind::ExecutionFailed,
        "A regular file used as a parent directory should retain ENOTDIR mapping"
    );
    check_environment_error(
        [&] {
            environment.write_text(
                "regular-file/child.txt",
                "changed",
                true
            );
        },
        EnvironmentErrorKind::ExecutionFailed,
        "A non-symlink ENOTDIR on write should not become PermissionDenied"
    );
    check(
        read_fixture_file(intermediate_file) == "protected",
        "A rejected write must not modify the regular intermediate file"
    );
}

void test_runs_allowlisted_executable()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    const ProcessResult result = run_child(
        environment,
        {"--child-exit", "0"}
    );
    check(
        result.stop_reason == ProcessStopReason::Exited &&
            result.exit_code == 0,
        "An allowlisted executable should run and exit successfully"
    );
}

void test_rejects_executable_not_in_allowlist()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {}, {});

    check_environment_error(
        [&] {
            (void)run_child(environment, {"--child-exit", "0"});
        },
        EnvironmentErrorKind::PermissionDenied,
        "An executable outside the allowlist should be rejected"
    );
}

void test_rejects_invalid_and_missing_executable_paths()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    check_environment_error(
        [&] {
            (void)environment.run_process(ProcessRequest{
                "relative-executable", {}, 1s, 128, 128
            });
        },
        EnvironmentErrorKind::InvalidArgument,
        "A relative executable path should be rejected"
    );

    const auto missing_executable = fixture.root() / "not-an-executable";
    check_environment_error(
        [&] {
            (void)environment.run_process(ProcessRequest{
                missing_executable.string(), {}, 1s, 128, 128
            });
        },
        EnvironmentErrorKind::NotFound,
        "A nonexistent executable path should report NotFound"
    );
}

void test_rejects_invalid_executable_allowlist_entries()
{
    TemporaryWorkspace fixture;
    const auto noncanonical_executable =
        test_executable.parent_path() / "." / test_executable.filename();

    for (const auto& invalid : {
             std::filesystem::path("relative-executable"),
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

void test_passes_arguments_without_shell_interpretation()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});
    const std::string argument = "literal; $HOME && not-a-command";

    const ProcessResult result = run_child(
        environment,
        {"--child-echo-argument", argument}
    );
    check(
        result.exit_code == 0 &&
            bytes_as_string(result.stdout_bytes) == argument,
        "An argument containing shell syntax should arrive unchanged as data"
    );
}

void test_rejects_nul_in_argument()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    check_environment_error(
        [&] {
            (void)run_child(
                environment,
                {"--child-echo-argument", std::string("before\0after", 12)}
            );
        },
        EnvironmentErrorKind::InvalidArgument,
        "An argument containing NUL should be rejected"
    );
}

void test_successful_process_reports_exit_code()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    const ProcessResult result = run_child(
        environment,
        {"--child-exit", "0"}
    );
    check(result.stop_reason == ProcessStopReason::Exited, "Expected Exited");
    check(result.exit_code == 0, "A successful process should return exit code 0");
    check(!result.signal_number.has_value(), "An exited process has no signal number");
    check(!result.truncated, "A process below the output limit is not truncated");
}

void test_captures_stdout_exactly()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    const ProcessResult result = run_child(environment, {"--child-streams"});
    check(
        bytes_as_string(result.stdout_bytes) == "stdout-exact",
        "stdout should be captured exactly"
    );
}

void test_captures_stderr_exactly()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    const ProcessResult result = run_child(environment, {"--child-streams"});
    check(
        bytes_as_string(result.stderr_bytes) == "stderr-exact",
        "stderr should be captured exactly"
    );
}

void test_returns_nonzero_exit_code()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    const ProcessResult result = run_child(
        environment,
        {"--child-exit", "23"}
    );
    check(result.stop_reason == ProcessStopReason::Exited, "Expected Exited");
    check(result.exit_code == 23, "The non-zero exit code should be preserved");
}

void test_timeout_reports_forced_stop_without_exit_code()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    const ProcessResult result = run_child(
        environment,
        {"--child-sleep"},
        100ms
    );
    check(
        result.stop_reason == ProcessStopReason::TimedOut,
        "A process exceeding its timeout should report TimedOut"
    );
    check(!result.exit_code.has_value(), "A timed-out process has no exit code");
    check(!result.truncated, "A timeout alone does not mean output was truncated");
}

void test_zero_timeout_uses_default_timeout()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    const ProcessResult result = run_child(
        environment,
        {"--child-sleep-ms", "250"},
        0ms
    );
    check(
        result.stop_reason == ProcessStopReason::Exited &&
            result.exit_code == 0,
        "A zero timeout should use the default timeout, not expire immediately"
    );
}

void test_rejects_invalid_timeout_bounds()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    check_environment_error(
        [&] {
            (void)run_child(environment, {"--child-exit", "0"}, -1ms);
        },
        EnvironmentErrorKind::InvalidArgument,
        "A negative timeout should be rejected"
    );
    check_environment_error(
        [&] {
            (void)run_child(environment, {"--child-exit", "0"}, 60s + 1ms);
        },
        EnvironmentErrorKind::InvalidArgument,
        "A timeout above 60 seconds should be rejected"
    );
    const ProcessResult maximum = run_child(
        environment,
        {"--child-exit", "0"},
        60s
    );
    check(
        maximum.stop_reason == ProcessStopReason::Exited &&
            maximum.exit_code == 0,
        "A timeout of exactly 60 seconds should be accepted"
    );
}

void test_zero_output_limit_stops_on_first_byte()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    const ProcessResult result = run_child(
        environment,
        {"--child-large-stdout"},
        2s,
        0,
        1024
    );
    check(
        result.stop_reason == ProcessStopReason::OutputLimit &&
            result.stdout_bytes.empty() &&
            result.truncated,
        "A zero stdout limit should stop on the first output byte"
    );
}

void test_rejects_output_limit_above_one_mib()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    check_environment_error(
        [&] {
            (void)run_child(
                environment,
                {"--child-exit", "0"},
                1s,
                1024U * 1024U + 1U
            );
        },
        EnvironmentErrorKind::InvalidArgument,
        "An output limit above 1 MiB should be rejected"
    );
}

void test_process_uses_workspace_as_working_directory()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    const ProcessResult result = run_child(
        environment,
        {"--child-current-directory"}
    );
    check(
        result.stop_reason == ProcessStopReason::Exited &&
            bytes_as_string(result.stdout_bytes) ==
                std::filesystem::canonical(fixture.root()).string(),
        "The child working directory should be the canonical workspace root"
    );
}

void test_timeout_cleans_up_process_group_descendants()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    const ProcessResult result = run_child(
        environment,
        {"--child-spawn-descendant"},
        300ms,
        128,
        128
    );
    check(
        result.stop_reason == ProcessStopReason::TimedOut,
        "The process group should be terminated after timeout"
    );

    const pid_t descendant = static_cast<pid_t>(
        std::stol(bytes_as_string(result.stdout_bytes))
    );
    errno = 0;
    check(
        ::kill(descendant, 0) < 0 && errno == ESRCH,
        "The SIGTERM-resistant descendant should be killed and reaped"
    );
}

void test_output_limit_reports_truncation_without_exit_code()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});
    constexpr std::size_t limit = 64;

    const ProcessResult result = run_child(
        environment,
        {"--child-large-stdout"},
        2s,
        limit,
        1024
    );
    check(
        result.stop_reason == ProcessStopReason::OutputLimit,
        "Output exceeding its limit should report OutputLimit"
    );
    check(result.stdout_bytes.size() == limit, "stdout should stop at its byte limit");
    check(result.truncated, "Output-limit termination should set truncated");
    check(!result.exit_code.has_value(), "An output-limited process has no exit code");
}

void test_stdout_limit_is_independent_of_stderr_limit()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});
    constexpr std::size_t stdout_limit = 64;

    const ProcessResult result = run_child(
        environment,
        {"--child-large-stdout-after-stderr"},
        2s,
        stdout_limit,
        128
    );
    check(
        result.stop_reason == ProcessStopReason::OutputLimit &&
            result.stdout_bytes.size() == stdout_limit &&
            bytes_as_string(result.stderr_bytes) == "stderr-before-limit" &&
            result.truncated,
        "stdout should be capped independently while stderr remains intact"
    );
}

void test_stderr_limit_is_independent_of_stdout_limit()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});
    constexpr std::size_t stderr_limit = 64;

    const ProcessResult result = run_child(
        environment,
        {"--child-large-stderr-after-stdout"},
        2s,
        128,
        stderr_limit
    );
    check(
        result.stop_reason == ProcessStopReason::OutputLimit &&
            bytes_as_string(result.stdout_bytes) == "stdout-before-limit" &&
            result.stderr_bytes.size() == stderr_limit &&
            result.truncated,
        "stderr should be capped independently while stdout remains intact"
    );
}

void test_signal_result_contains_signal_number()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    const ProcessResult result = run_child(environment, {"--child-signal"});
    check(
        result.stop_reason == ProcessStopReason::Signaled,
        "A process terminated by a signal should report Signaled"
    );
    check(!result.exit_code.has_value(), "A signaled process has no exit code");
    check(
        result.signal_number == SIGTERM,
        "The terminating signal number should be preserved"
    );
}

void test_passes_only_allowlisted_environment_variables()
{
    const char* parent_path = std::getenv("PATH");
    check(parent_path != nullptr, "PATH must be available to test environment filtering");

    TemporaryWorkspace fixture;
    NativeEnvironment environment(
        fixture.root(),
        {test_executable},
        {"PATH"}
    );
    const ProcessResult allowed = run_child(
        environment,
        {"--child-environment", "PATH"}
    );
    check(
        bytes_as_string(allowed.stdout_bytes) == parent_path,
        "An allowlisted variable should be passed with its parent value"
    );

    NativeEnvironment filtered_environment(
        fixture.root(),
        {test_executable},
        {}
    );
    const ProcessResult filtered = run_child(
        filtered_environment,
        {"--child-environment", "PATH"}
    );
    check(
        bytes_as_string(filtered.stdout_bytes) == "<missing>",
        "A variable not in the allowlist must not be passed to the process"
    );
}

ToolResult run_exec_tool(
    NativeEnvironment& environment,
    std::vector<std::string> arguments,
    ExecToolConfig config = {}
)
{
    ExecTool tool(environment, config);
    nlohmann::json arguments_json{
        {"executable", test_executable.string()},
        {"arguments", arguments}
    };
    return tool.execute(arguments_json);
}

void test_exec_tool_runs_allowlisted_executable()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    const ToolResult result = run_exec_tool(
        environment, {"--child-streams"});
    check(result.success(), "ExecTool should succeed for an allowlisted executable");
    check(result.data()["exit_code"] == 0, "ExecTool should report exit code 0");
    check(result.data()["stdout"] == "stdout-exact",
          "ExecTool should capture stdout exactly");
    check(result.data()["stderr"] == "stderr-exact",
          "ExecTool should capture stderr exactly");
    check(result.data()["truncated"] == false,
          "small output must not be process-truncated");
    check(result.data()["response_truncated"] == false,
          "small output must not be response-truncated");
    check(result.data()["stdout_captured_size_bytes"] == 12,
          "ExecTool should preserve the original stdout size");
}

void test_exec_tool_passes_arguments_without_shell_interpretation()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});
    const std::string argument = "literal; $HOME && not-a-command";

    const ToolResult result = run_exec_tool(
        environment, {"--child-echo-argument", argument});
    check(result.success(), "ExecTool should succeed for a literal argument");
    check(result.data()["stdout"] == argument,
          "an argument containing shell syntax should arrive unchanged as data");
}

void test_exec_tool_returns_nonzero_exit_code_as_success()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    const ToolResult result = run_exec_tool(
        environment, {"--child-exit", "23"});
    check(result.success(),
          "a non-zero exit code is not a Tool execution failure");
    check(result.data()["exit_code"] == 23,
          "the non-zero exit code should be preserved");
}

void test_exec_tool_timeout_maps_to_timeout_error()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});
    ExecToolConfig config;
    config.timeout = 100ms;

    const ToolResult result = run_exec_tool(
        environment, {"--child-sleep"}, config);
    check(!result.success(), "a timed-out process must be an error result");
    check(result.error().has_value() &&
          result.error()->code == ErrorCode::Timeout,
          "timeout should map to ErrorCode::Timeout");
    check(result.data().is_null(), "timeout must not expose partial output");
}

void test_exec_tool_stdout_limit_truncates_process_output()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});
    ExecToolConfig config;
    config.timeout = 2s;
    config.stdout_limit_bytes = 64;
    config.stderr_limit_bytes = 1024;

    const ToolResult result = run_exec_tool(
        environment, {"--child-large-stdout"}, config);
    check(result.success(), "output-limit termination should still succeed");
    check(result.data()["truncated"] == true,
          "process truncation should be reported");
    check(result.data()["response_truncated"] == false,
          "64 captured bytes must fit the response budget");
    check(result.data()["exit_code"].is_null(),
          "a forcibly stopped process has no exit code");
    check(result.data()["stdout"].get<std::string>().size() == 64,
          "stdout should stop at its configured limit");
    check(result.data()["stdout_captured_size_bytes"] == 64,
          "original size is the captured (process-truncated) size");
}

void test_exec_tool_stderr_limit_truncates_process_output()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});
    ExecToolConfig config;
    config.timeout = 2s;
    config.stdout_limit_bytes = 1024;
    config.stderr_limit_bytes = 64;

    const ToolResult result = run_exec_tool(
        environment, {"--child-large-stderr-after-stdout"}, config);
    check(result.success(), "stderr limit termination should still succeed");
    check(result.data()["truncated"] == true,
          "process truncation should be reported for stderr");
    check(result.data()["stdout"] == "stdout-before-limit",
          "stdout below its own limit should remain intact");
    check(result.data()["stderr"].get<std::string>().size() == 64,
          "stderr should stop at its configured limit");
}

void test_exec_tool_rejects_executable_outside_allowlist()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {}, {});

    const ToolResult result = run_exec_tool(
        environment, {"--child-exit", "0"});
    check(!result.success(), "a non-allowlisted executable must be rejected");
    check(result.error().has_value() &&
          result.error()->code == ErrorCode::PermissionDenied,
          "allowlist rejection should map to PermissionDenied");
}

void test_exec_tool_invalid_utf8_output_fails_without_streams()
{
    TemporaryWorkspace fixture;
    NativeEnvironment environment(fixture.root(), {test_executable}, {});

    const ToolResult result = run_exec_tool(
        environment, {"--child-invalid-utf8"});
    check(!result.success(), "invalid UTF-8 output must fail (P3-D50)");
    check(result.error().has_value() &&
          result.error()->code == ErrorCode::ExecutionFailed,
          "invalid UTF-8 output should map to ExecutionFailed");
    check(result.data().is_null(),
          "neither stream may be exposed when one is invalid UTF-8");
}

} // namespace

int main(int argc, char* argv[])
{
    if (argc > 1 && std::string_view(argv[1]).starts_with("--child-")) {
        return child_main(argc, argv);
    }

    try {
        test_executable = std::filesystem::canonical(argv[0]);
    }
    catch (const std::filesystem::filesystem_error& error) {
        std::cerr << "Unable to resolve test executable: " << error.what() << '\n';
        return 1;
    }
    if (!std::filesystem::is_regular_file(test_executable)) {
        std::cerr << "Test executable is not a regular file\n";
        return 1;
    }

    run_test("reads text file", test_reads_text_file);
    run_test(
        "ReadFileTool reads through NativeEnvironment",
        test_read_file_tool_uses_native_environment
    );
    run_test("missing text file reports NotFound", test_missing_text_file_reports_not_found);
    run_test("reads binary bytes unchanged", test_reads_binary_bytes_unchanged);
    run_test("writes a new file", test_writes_new_file);
    run_test("rejects overwrite when disabled", test_rejects_overwrite_when_disabled);
    run_test("overwrites file when enabled", test_overwrites_file_when_enabled);
    run_test("does not create missing parent directory", test_does_not_create_missing_parent_directory);
    run_test("invalid UTF-8 fails without returning text", test_invalid_utf8_fails_without_returning_text);
    run_test("rejects absolute paths", test_rejects_absolute_paths);
    run_test("rejects parent-directory traversal", test_rejects_parent_directory_traversal);
    run_test("rejects empty and NUL paths", test_rejects_empty_and_nul_paths);
    run_test("rejects invalid workspace roots", test_rejects_invalid_workspace_roots);
    run_test("canonicalizes workspace root", test_canonicalizes_workspace_root);
    run_test("rejects symlink to workspace file", test_rejects_symlink_to_workspace_file);
    run_test("rejects symlink to outside workspace", test_rejects_symlink_to_outside_workspace);
    run_test("rejects intermediate symlink on read", test_rejects_intermediate_symlink_on_read);
    run_test("rejects intermediate symlink on write", test_rejects_intermediate_symlink_on_write);
    run_test("rejects regular file as intermediate directory", test_rejects_regular_file_as_intermediate_directory);
    run_test("runs allowlisted executable", test_runs_allowlisted_executable);
    run_test("rejects executable outside allowlist", test_rejects_executable_not_in_allowlist);
    run_test("rejects invalid and missing executable paths", test_rejects_invalid_and_missing_executable_paths);
    run_test("rejects invalid executable allowlist entries", test_rejects_invalid_executable_allowlist_entries);
    run_test("passes arguments without shell interpretation", test_passes_arguments_without_shell_interpretation);
    run_test("rejects NUL in argument", test_rejects_nul_in_argument);
    run_test("successful process reports exit code", test_successful_process_reports_exit_code);
    run_test("captures stdout exactly", test_captures_stdout_exactly);
    run_test("captures stderr exactly", test_captures_stderr_exactly);
    run_test("returns non-zero exit code", test_returns_nonzero_exit_code);
    run_test("timeout reports forced stop without exit code", test_timeout_reports_forced_stop_without_exit_code);
    run_test("zero timeout uses default", test_zero_timeout_uses_default_timeout);
    run_test("rejects invalid timeout bounds", test_rejects_invalid_timeout_bounds);
    run_test("zero output limit stops on first byte", test_zero_output_limit_stops_on_first_byte);
    run_test("rejects output limit above 1 MiB", test_rejects_output_limit_above_one_mib);
    run_test("uses workspace as process working directory", test_process_uses_workspace_as_working_directory);
    run_test("timeout cleans up process-group descendants", test_timeout_cleans_up_process_group_descendants);
    run_test("output limit reports truncation without exit code", test_output_limit_reports_truncation_without_exit_code);
    run_test("stdout limit is independent of stderr limit", test_stdout_limit_is_independent_of_stderr_limit);
    run_test("stderr limit is independent of stdout limit", test_stderr_limit_is_independent_of_stdout_limit);
    run_test("signal result contains signal number", test_signal_result_contains_signal_number);
    run_test("passes only allowlisted environment variables", test_passes_only_allowlisted_environment_variables);
    run_test("ExecTool runs allowlisted executable", test_exec_tool_runs_allowlisted_executable);
    run_test("ExecTool passes arguments without shell", test_exec_tool_passes_arguments_without_shell_interpretation);
    run_test("ExecTool returns nonzero exit code as success", test_exec_tool_returns_nonzero_exit_code_as_success);
    run_test("ExecTool timeout maps to Timeout", test_exec_tool_timeout_maps_to_timeout_error);
    run_test("ExecTool stdout limit truncates process output", test_exec_tool_stdout_limit_truncates_process_output);
    run_test("ExecTool stderr limit truncates process output", test_exec_tool_stderr_limit_truncates_process_output);
    run_test("ExecTool rejects executable outside allowlist", test_exec_tool_rejects_executable_outside_allowlist);
    run_test("ExecTool invalid UTF-8 output fails", test_exec_tool_invalid_utf8_output_fails_without_streams);

    std::cout << "\n========== TEST SUMMARY ==========\n";
    std::cout << "Total tests: " << total_tests << '\n';
    std::cout << "Passed:      " << total_tests - failed_tests << '\n';
    std::cout << "Failed:      " << failed_tests << '\n';
    std::cout << "==================================\n";
    return failed_tests == 0 ? 0 : 1;
}
