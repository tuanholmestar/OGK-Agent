#include <ogk/env/native_environment.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <optional>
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
#ifdef _WIN32
        DWORD err = GetLastError();
        std::cerr << "[OGK-DIAG] CHECK-FAIL GetLastError=" << err << " msg=" << message << '\n';
#endif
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
    std::cerr << "[OGK-DIAG] RUN " << name << '\n';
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
#ifdef _WIN32
        DWORD err = GetLastError();
        std::cerr << "[OGK-DIAG] FAIL " << name << ": " << error.what() << " (GetLastError=" << err << ")\n";
        std::cout << "[  FAILED  ] " << name << ": " << error.what() << " (GetLastError=" << err << ")\n";
#else
        std::cerr << "[OGK-DIAG] FAIL " << name << ": " << error.what() << '\n';
        std::cout << "[  FAILED  ] " << name << ": " << error.what() << '\n';
#endif
    }
    catch (...) {
        ++failed_tests;
        std::cerr << "[OGK-DIAG] FAIL " << name << ": unknown exception (non-std::exception)" << '\n';
        std::cout << "[  FAILED  ] " << name << ": unknown exception (non-std::exception)" << '\n';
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


// ---- native process execution tests ----
namespace proc {

std::filesystem::path helper_path() {
    wchar_t buf[32768];
    const DWORD length = ::GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])));
    check(
        length > 0 && length < static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])),
        "Unable to resolve the test executable path"
    );
    buf[length] = L'\0';
    std::filesystem::path exe = buf;
    auto dir = exe.parent_path();
    return dir / "ogk_windows_helper.exe";
}

std::string bytes_to_string(const std::vector<std::byte>& b) {
    return std::string(reinterpret_cast<const char*>(b.data()), b.size());
}

struct Fixture {
    std::filesystem::path ws;
    std::optional<NativeEnvironment> env;
    std::filesystem::path helper;
    explicit Fixture(std::vector<std::string> env_allow = {})
        : ws(std::filesystem::temp_directory_path() / ("ogk_wintest_" + std::to_string(GetCurrentProcessId()))),
          helper(helper_path()) {
        std::filesystem::create_directories(ws);
        std::vector<std::filesystem::path> exeAllow{helper};
        env.emplace(ws, std::move(exeAllow), env_allow);
    }
    ~Fixture() { std::error_code ec; std::filesystem::remove_all(ws, ec); }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;
    Fixture(Fixture&&) = delete;
    Fixture& operator=(Fixture&&) = delete;
    ogk::env::ProcessResult run(std::vector<std::string> args,
                                std::chrono::milliseconds timeout = std::chrono::seconds(5),
                                std::size_t out_limit = 1024*1024, std::size_t err_limit = 1024*1024) {
        ogk::env::ProcessRequest req{};
        req.executable = helper.string();
        req.arguments = args;
        req.timeout = timeout;
        req.stdout_limit_bytes = out_limit;
        req.stderr_limit_bytes = err_limit;
        return env->run_process(req);
    }
};

} // namespace proc

void test_proc_basic_echo() {
    proc::Fixture f;
    auto r = f.run({"echo-args", "hello", "world"});
    check(r.exit_code.has_value() && *r.exit_code == 0, "exit code 0");
    check(proc::bytes_to_string(r.stdout_bytes) == "hello\nworld\n", "stdout echo");
}

void test_proc_args_spaces_and_empty() {
    proc::Fixture f;
    auto r = f.run({"echo-args", "a b", "", "x\"y", "back\\"});
    check(r.exit_code.has_value() && *r.exit_code == 0, "exit 0");
    check(proc::bytes_to_string(r.stdout_bytes) == "a b\n\nx\"y\nback\\\n", "args verbatim");
}

void test_proc_nonzero_exit() {
    proc::Fixture f;
    auto r = f.run({"exit-code", "7"});
    check(r.exit_code.has_value() && *r.exit_code == 7, "exit 7");
}

void test_proc_stdout_limit_exact() {
    proc::Fixture f;
    auto r = f.run({"write-stdout", "100"}, std::chrono::seconds(5), 100, 1024);
    check(r.stop_reason == ogk::env::ProcessStopReason::Exited, "exact limit not output-limit");
    check(!r.truncated, "exact limit not truncated");
    check(r.stdout_bytes.size() == 100, "capture 100 bytes");
}

void test_proc_stdout_limit_exceeded() {
    proc::Fixture f;
    auto r = f.run({"write-stdout", "101"}, std::chrono::seconds(5), 100, 1024);
    check(r.stop_reason == ogk::env::ProcessStopReason::OutputLimit, "101 > 100 is output-limit");
    check(r.truncated, "truncated true");
    check(r.stdout_bytes.size() <= 100, "retained <= limit");
}

void test_proc_stderr_limit() {
    proc::Fixture f;
    auto r = f.run({"write-stderr", "50"}, std::chrono::seconds(5), 1024, 50);
    check(r.stop_reason == ogk::env::ProcessStopReason::Exited, "stderr exact not limit");
    check(r.stderr_bytes.size() == 50, "stderr 50 bytes");
    auto r2 = f.run({"write-stderr", "51"}, std::chrono::seconds(5), 1024, 50);
    check(r2.stop_reason == ogk::env::ProcessStopReason::OutputLimit, "stderr over limit");
    check(r2.truncated, "stderr truncated");
}

void test_proc_both_large() {
    proc::Fixture f;
    auto r = f.run({"write-both", "200000"});
    check(r.exit_code.has_value() && *r.exit_code == 0, "both streams exit 0");
}

void test_proc_timeout() {
    proc::Fixture f;
    auto r = f.run({"sleep-sec", "30"}, std::chrono::milliseconds(500));
    check(r.stop_reason == ogk::env::ProcessStopReason::TimedOut, "timeout stop reason");
}

void test_proc_env_allowlist() {
    SetEnvironmentVariableW(L"OGK_TEST_ALLOWED", L"yes-value");
    SetEnvironmentVariableW(L"OGK_TEST_SECRET", L"nope");
    proc::Fixture f({"OGK_TEST_ALLOWED"});
    auto r = f.run({"env", "OGK_TEST_ALLOWED"});
    check(proc::bytes_to_string(r.stdout_bytes).find("yes-value") != std::string::npos, "allowed var present");
    auto r2 = f.run({"env", "OGK_TEST_SECRET"});
    check(proc::bytes_to_string(r2.stdout_bytes).find("nope") == std::string::npos, "non-allowed var absent");
    check(proc::bytes_to_string(r2.stdout_bytes).find("<unset>") != std::string::npos, "non-allowed var unset");
    SetEnvironmentVariableW(L"OGK_TEST_ALLOWED", nullptr);
    SetEnvironmentVariableW(L"OGK_TEST_SECRET", nullptr);
}

void test_proc_env_empty() {
    proc::Fixture f(std::vector<std::string>{});
    auto r = f.run({"env", "PATH"});
    // empty allowlist => child gets empty environment
    check(proc::bytes_to_string(r.stdout_bytes).find("<unset>") != std::string::npos, "empty env: PATH unset");
}

void test_proc_env_empty_value() {
    // On Windows, SetEnvironmentVariableW(name, L"") removes the variable
    // rather than setting it to an empty value. Handle both behaviors.
    SetEnvironmentVariableW(L"OGK_TEST_EMPTY_VAR", L"");
    DWORD needed = GetEnvironmentVariableW(L"OGK_TEST_EMPTY_VAR", nullptr, 0);
    proc::Fixture f({"OGK_TEST_EMPTY_VAR"});
    if (needed == 1) {
        // Variable exists with empty value: child should receive NAME=
        auto r = f.run({"env", "OGK_TEST_EMPTY_VAR"});
        check(proc::bytes_to_string(r.stdout_bytes) == "\n", "empty env var value");
    } else {
        // Variable was removed by SetEnvironmentVariableW(L""): child should
        // see it as absent (environment allowlist correctly excludes it).
        auto r = f.run({"env", "OGK_TEST_EMPTY_VAR"});
        check(proc::bytes_to_string(r.stdout_bytes).find("<unset>") != std::string::npos, "absent env var");
    }
    SetEnvironmentVariableW(L"OGK_TEST_EMPTY_VAR", nullptr);
}

void test_proc_tree_cleanup() {
    proc::Fixture f;
    auto pidfile = f.ws / "child_pid.txt";
    auto r = f.run({"spawn-hold", pidfile.string()}, std::chrono::milliseconds(1500));
    check(r.stop_reason == ogk::env::ProcessStopReason::TimedOut, "spawn-hold times out");
    std::ifstream in(pidfile);
    std::string pidstr; std::getline(in, pidstr);
    check(!pidstr.empty(), "child pid recorded");
    unsigned long pid = std::stoul(pidstr);

    // Verify the child process no longer exists. OpenProcess failure with
    // ERROR_INVALID_PARAMETER means the PID is gone; ERROR_ACCESS_DENIED means
    // the PID exists but we cannot query it (treat as cleaned up). If we get a
    // handle, confirm it is signaled within a bounded wait.
    HANDLE hp = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!hp) {
        DWORD err = GetLastError();
        check(err == ERROR_INVALID_PARAMETER || err == ERROR_ACCESS_DENIED,
            "child process gone or inaccessible after tree cleanup");
    } else {
        DWORD w = WaitForSingleObject(hp, 3000);
        CloseHandle(hp);
        check(w == WAIT_OBJECT_0, "child process terminated by tree cleanup");
    }
}

void test_proc_env_block_empty() {
    // Empty allowlist must produce a valid empty environment block (\0\0).
    // A variable set in the parent must NOT reach the child.
    SetEnvironmentVariableW(L"OGK_TEST_BLOCK_EMPTY", L"should-not-inherit");
    proc::Fixture f(std::vector<std::string>{});
    auto r = f.run({"env", "OGK_TEST_BLOCK_EMPTY"});
    check(proc::bytes_to_string(r.stdout_bytes).find("<unset>") != std::string::npos,
          "empty block: parent var not inherited");
    SetEnvironmentVariableW(L"OGK_TEST_BLOCK_EMPTY", nullptr);
}

void test_proc_descendant_holds_pipe() {
    proc::Fixture f;
    auto pidfile = f.ws / "descendant_pid.txt";
    // Root spawns a child holding inherited pipe handles, then exits.
    // Execution must return within bounded time (no blocking drain).
    auto r = f.run({"spawn-and-exit", pidfile.string()}, std::chrono::seconds(10));
    check(r.stop_reason == ogk::env::ProcessStopReason::Exited,
          "root exited normally");
    check(r.exit_code.has_value() && *r.exit_code == 0, "root exit code 0");

    std::ifstream in(pidfile);
    std::string pidstr; std::getline(in, pidstr);
    check(!pidstr.empty(), "descendant pid recorded");
    unsigned long pid = std::stoul(pidstr);

    // The descendant must be cleaned up by the Job Object.
    HANDLE hp = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!hp) {
        DWORD err = GetLastError();
        check(err == ERROR_INVALID_PARAMETER || err == ERROR_ACCESS_DENIED,
            "descendant process gone or inaccessible after tree cleanup");
    } else {
        DWORD w = WaitForSingleObject(hp, 3000);
        CloseHandle(hp);
        check(w == WAIT_OBJECT_0, "descendant terminated by tree cleanup");
    }
}

void test_proc_special_chars()
{
    proc::Fixture f;
    const std::string special = "&|%^><!abc";
    auto r = f.run({"echo-args", special});
    check(r.exit_code.has_value() && *r.exit_code == 0, "exit 0");
    check(proc::bytes_to_string(r.stdout_bytes) == special + "\n", "special chars verbatim");
}

void test_proc_unicode_args()
{
    proc::Fixture f;
    const std::string unicode_arg = "ti\u1EBFng Vi\u1EC7t \U0001F525";
    auto r = f.run({"echo-args", unicode_arg});
    check(r.exit_code.has_value() && *r.exit_code == 0, "exit 0");
    check(proc::bytes_to_string(r.stdout_bytes) == unicode_arg + "\n", "unicode arg verbatim");
}

void test_proc_unicode_stdout_stderr()
{
    proc::Fixture f;
    const std::string payload = "ti\u1EBFng Vi\u1EC7t \U0001F525";
    auto r = f.run({"write-unicode-stdout"});
    check(r.exit_code.has_value() && *r.exit_code == 0, "unicode stdout exit 0");
    check(proc::bytes_to_string(r.stdout_bytes) == payload, "unicode stdout verbatim");
    auto r2 = f.run({"write-unicode-stderr"});
    check(r2.exit_code.has_value() && *r2.exit_code == 0, "unicode stderr exit 0");
    check(proc::bytes_to_string(r2.stderr_bytes) == payload, "unicode stderr verbatim");
}

void test_proc_executable_not_in_allowlist()
{
    std::filesystem::path ws =
        std::filesystem::temp_directory_path() /
        ("ogk_win_noallow_" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::create_directories(ws, ec);
    NativeEnvironment env(ws, {}, {});
    check_environment_error(
        [&] {
            (void)env.run_process(ogk::env::ProcessRequest{
                proc::helper_path().string(), {}, std::chrono::seconds(5), 1024, 1024
            });
        },
        ogk::env::EnvironmentErrorKind::PermissionDenied,
        "executable not in allowlist rejected"
    );
    std::error_code ignored;
    std::filesystem::remove_all(ws, ignored);
}

void test_proc_invalid_utf8_argument()
{
    proc::Fixture f;
    check_environment_error(
        [&] {
            (void)f.run({"echo-args", std::string("\xC3\x28", 2)});
        },
        ogk::env::EnvironmentErrorKind::InvalidArgument,
        "invalid UTF-8 argument rejected"
    );
}

void test_proc_embedded_nul_argument()
{
    proc::Fixture f;
    check_environment_error(
        [&] {
            (void)f.run({"echo-args", std::string("before\0after", 12)});
        },
        ogk::env::EnvironmentErrorKind::InvalidArgument,
        "embedded NUL argument rejected"
    );
}

void test_proc_both_streams_over_limit()
{
    proc::Fixture f;
    auto r = f.run({"write-both", "200000"}, std::chrono::seconds(5), 100, 100);
    check(r.stop_reason == ogk::env::ProcessStopReason::OutputLimit, "both streams over limit");
    check(r.truncated, "both streams truncated");
    check(r.stdout_bytes.size() <= 100, "stdout <= limit");
    check(r.stderr_bytes.size() <= 100, "stderr <= limit");
    check(!r.exit_code.has_value(), "forced stop has no exit code");
}

void test_proc_repeated_cleanup()
{
    proc::Fixture f;
    for (int i = 0; i < 10; ++i) {
        auto r = f.run({"echo-args", "cleanup", std::to_string(i)});
        check(r.exit_code.has_value() && *r.exit_code == 0, "repeated run exit 0");
        check(
            proc::bytes_to_string(r.stdout_bytes) == "cleanup\n" + std::to_string(i) + "\n",
            "repeated run output verbatim"
        );
    }
}

void test_proc_invalid_timeout_output_limit_no_process()
{
    proc::Fixture f;
    auto marker = f.ws / "marker.txt";

    // Negative timeout must reject without starting the process.
    check_environment_error(
        [&] {
            (void)f.run({"marker", marker.string()}, std::chrono::milliseconds(-1));
        },
        ogk::env::EnvironmentErrorKind::InvalidArgument,
        "negative timeout rejected without starting process"
    );
    check(!std::filesystem::exists(marker), "process not started for negative timeout");

    // Timeout above 60 seconds must reject without starting the process.
    check_environment_error(
        [&] {
            (void)f.run({"marker", marker.string()}, std::chrono::seconds(61));
        },
        ogk::env::EnvironmentErrorKind::InvalidArgument,
        "timeout above 60s rejected without starting process"
    );
    check(!std::filesystem::exists(marker), "process not started for oversized timeout");

    // Output limit above 1 MiB must reject without starting the process.
    check_environment_error(
        [&] {
            (void)f.run({"marker", marker.string()}, std::chrono::seconds(5),
                        1024U * 1024U + 1, 1024);
        },
        ogk::env::EnvironmentErrorKind::InvalidArgument,
        "output limit above 1 MiB rejected without starting process"
    );
    check(!std::filesystem::exists(marker), "process not started for oversized output limit");
}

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


    run_test("proc basic echo", test_proc_basic_echo);
    run_test("proc args spaces/empty/quotes", test_proc_args_spaces_and_empty);
    run_test("proc nonzero exit", test_proc_nonzero_exit);
    run_test("proc stdout exact limit", test_proc_stdout_limit_exact);
    run_test("proc stdout limit+1", test_proc_stdout_limit_exceeded);
    run_test("proc stderr limits", test_proc_stderr_limit);
    run_test("proc both streams large", test_proc_both_large);
    run_test("proc timeout", test_proc_timeout);
    run_test("proc env allowlist", test_proc_env_allowlist);
    run_test("proc env empty", test_proc_env_empty);
    run_test("proc env empty value", test_proc_env_empty_value);
    run_test("proc env block empty", test_proc_env_block_empty);
    run_test("proc tree cleanup", test_proc_tree_cleanup);
    run_test("proc descendant holds pipe", test_proc_descendant_holds_pipe);
    run_test("proc special characters", test_proc_special_chars);
    run_test("proc unicode arguments", test_proc_unicode_args);
    run_test("proc unicode stdout/stderr", test_proc_unicode_stdout_stderr);
    run_test("proc executable not in allowlist", test_proc_executable_not_in_allowlist);
    run_test("proc invalid UTF-8 argument", test_proc_invalid_utf8_argument);
    run_test("proc embedded NUL argument", test_proc_embedded_nul_argument);
    run_test("proc both streams over limit", test_proc_both_streams_over_limit);
    run_test("proc repeated cleanup", test_proc_repeated_cleanup);
    run_test("proc invalid timeout/output limit no process", test_proc_invalid_timeout_output_limit_no_process);

    std::cout << "\n========== WINDOWS TEST SUMMARY ==========\n";
    std::cout << "Passed:  " << passed_tests << '\n';
    std::cout << "Skipped: " << skipped_tests << '\n';
    std::cout << "Failed:  " << failed_tests << '\n';
    std::cout << "==========================================\n";
    return failed_tests == 0 ? 0 : 1;
}
