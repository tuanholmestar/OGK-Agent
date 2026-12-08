#include <ogk/env/native_environment.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <poll.h>
#include <string>
#include <string_view>
#include <system_error>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include <fcntl.h>

namespace ogk::env {
namespace {

constexpr std::size_t kMaxOutputBytes = 1024U * 1024U;
constexpr auto kDefaultTimeout = std::chrono::seconds(10);
constexpr auto kMaxTimeout = std::chrono::seconds(60);
constexpr auto kTerminationGrace = std::chrono::milliseconds(100);

struct SupervisorStart {
    pid_t process_group;
    int error_number;
};

struct SupervisorFinish {
    int process_status;
    int error_number;
};

class FileDescriptor {
public:
    explicit FileDescriptor(int value = -1) noexcept : value_(value) {}

    ~FileDescriptor() {
        reset();
    }

    FileDescriptor(const FileDescriptor&) = delete;
    FileDescriptor& operator=(const FileDescriptor&) = delete;

    FileDescriptor(FileDescriptor&& other) noexcept
        : value_(std::exchange(other.value_, -1)) {}

    FileDescriptor& operator=(FileDescriptor&& other) noexcept {
        if (this != &other) {
            reset();
            value_ = std::exchange(other.value_, -1);
        }
        return *this;
    }

    [[nodiscard]] int get() const noexcept {
        return value_;
    }

    void reset(int value = -1) noexcept {
        if (value_ >= 0) {
            ::close(value_);
        }
        value_ = value;
    }

private:
    int value_;
};

struct Pipe {
    FileDescriptor read_end;
    FileDescriptor write_end;
};

[[nodiscard]] EnvironmentErrorKind error_kind_from_errno(int error) {
    if (error == ENOENT) {
        return EnvironmentErrorKind::NotFound;
    }
    if (error == EACCES || error == EPERM) {
        return EnvironmentErrorKind::PermissionDenied;
    }
    if (error == EAGAIN || error == ENOMEM) {
        return EnvironmentErrorKind::ResourceUnavailable;
    }
    return EnvironmentErrorKind::ExecutionFailed;
}

[[nodiscard]] EnvironmentErrorKind error_kind_from_filesystem_error(
    const std::error_code& error
) {
    if (error == std::errc::no_such_file_or_directory) {
        return EnvironmentErrorKind::NotFound;
    }
    if (error == std::errc::permission_denied) {
        return EnvironmentErrorKind::PermissionDenied;
    }
    return EnvironmentErrorKind::ExecutionFailed;
}

[[noreturn]] void throw_error(
    EnvironmentErrorKind kind,
    const char* message
) {
    throw EnvironmentError(kind, message);
}

[[nodiscard]] int promote_descriptor(int descriptor) {
    if (descriptor >= STDERR_FILENO + 1) {
        return descriptor;
    }
    const int promoted = ::fcntl(descriptor, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    if (promoted < 0) {
        const int error = errno;
        throw EnvironmentError(
            error_kind_from_errno(error),
            "Unable to prepare process pipe"
        );
    }
    ::close(descriptor);
    return promoted;
}

[[nodiscard]] Pipe make_pipe() {
    int descriptors[2];
    if (::pipe2(descriptors, O_CLOEXEC) < 0) {
        const int error = errno;
        throw EnvironmentError(
            error_kind_from_errno(error),
            "Unable to create process pipe"
        );
    }

    try {
        descriptors[0] = promote_descriptor(descriptors[0]);
        descriptors[1] = promote_descriptor(descriptors[1]);
    } catch (...) {
        if (descriptors[0] >= 0) {
            ::close(descriptors[0]);
        }
        if (descriptors[1] >= 0) {
            ::close(descriptors[1]);
        }
        throw;
    }

    return Pipe{
        FileDescriptor(descriptors[0]),
        FileDescriptor(descriptors[1])
    };
}

void set_nonblocking(int descriptor) {
    const int flags = ::fcntl(descriptor, F_GETFL);
    if (flags < 0 || ::fcntl(descriptor, F_SETFL, flags | O_NONBLOCK) < 0) {
        const int error = errno;
        throw EnvironmentError(
            error_kind_from_errno(error),
            "Unable to configure process pipe"
        );
    }
}

[[nodiscard]] bool write_all(
    int descriptor,
    const void* buffer,
    std::size_t size
) noexcept {
    const auto* bytes = static_cast<const std::byte*>(buffer);
    std::size_t written = 0;
    while (written < size) {
        const ssize_t count =
            ::write(descriptor, bytes + written, size - written);
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (count == 0) {
            return false;
        }
        written += static_cast<std::size_t>(count);
    }
    return true;
}

[[nodiscard]] bool read_exact(
    int descriptor,
    void* buffer,
    std::size_t size
) noexcept {
    auto* bytes = static_cast<std::byte*>(buffer);
    std::size_t received = 0;
    while (received < size) {
        const ssize_t count =
            ::read(descriptor, bytes + received, size - received);
        if (count == 0) {
            return false;
        }
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        received += static_cast<std::size_t>(count);
    }
    return true;
}

[[noreturn]] void child_fail(int error_pipe, int error_number) noexcept {
    (void)write_all(error_pipe, &error_number, sizeof(error_number));
    _exit(127);
}

void close_inherited_descriptors(
    int preserve_descriptor,
    long descriptor_limit
) noexcept {
#if defined(SYS_close_range)
    if (
        ::syscall(
            SYS_close_range,
            static_cast<unsigned int>(STDERR_FILENO + 1),
            UINT_MAX,
            1U << 2
        ) == 0
    ) {
        return;
    }
#endif

    const long upper_bound = descriptor_limit > 0 ? descriptor_limit : 65536;
    for (long descriptor = STDERR_FILENO + 1;
         descriptor < upper_bound;
         ++descriptor) {
        if (descriptor != preserve_descriptor) {
            ::close(static_cast<int>(descriptor));
        }
    }
}

void close_if_open(int descriptor) noexcept {
    if (descriptor >= 0) {
        ::close(descriptor);
    }
}

[[noreturn]] void execute_worker(
    const int stdout_pipe[2],
    const int stderr_pipe[2],
    const int launch_pipe[2],
    const int control_pipe[2],
    const char* working_directory,
    char* const arguments[],
    char* const environment[],
    long descriptor_limit
) noexcept {
    const int launch_error_fd = launch_pipe[1];

    if (::setpgid(0, 0) < 0) {
        child_fail(launch_error_fd, errno);
    }

    const int null_input = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (null_input < 0) {
        child_fail(launch_error_fd, errno);
    }

    if (
        null_input == STDIN_FILENO
            ? ::fcntl(null_input, F_SETFD, 0) < 0
            : ::dup2(null_input, STDIN_FILENO) < 0
    ) {
        child_fail(launch_error_fd, errno);
    }
    if (::dup2(stdout_pipe[1], STDOUT_FILENO) < 0) {
        child_fail(launch_error_fd, errno);
    }
    if (::dup2(stderr_pipe[1], STDERR_FILENO) < 0) {
        child_fail(launch_error_fd, errno);
    }

    if (null_input != STDIN_FILENO) {
        close_if_open(null_input);
    }
    close_if_open(stdout_pipe[0]);
    close_if_open(stdout_pipe[1]);
    close_if_open(stderr_pipe[0]);
    close_if_open(stderr_pipe[1]);
    close_if_open(launch_pipe[0]);
    close_if_open(control_pipe[0]);
    close_if_open(control_pipe[1]);
    close_inherited_descriptors(launch_error_fd, descriptor_limit);

    if (::chdir(working_directory) < 0) {
        child_fail(launch_error_fd, errno);
    }

    ::execve(arguments[0], arguments, environment);
    child_fail(launch_error_fd, errno);
}

[[noreturn]] void supervisor_process(
    const int stdout_pipe[2],
    const int stderr_pipe[2],
    const int launch_pipe[2],
    const int control_pipe[2],
    const char* working_directory,
    char* const arguments[],
    char* const environment[],
    long descriptor_limit
) noexcept {
    close_if_open(stdout_pipe[0]);
    close_if_open(stderr_pipe[0]);
    close_if_open(launch_pipe[0]);
    close_if_open(control_pipe[0]);

    if (::prctl(PR_SET_CHILD_SUBREAPER, 1) < 0) {
        const SupervisorStart start{-1, errno};
        (void)write_all(control_pipe[1], &start, sizeof(start));
        _exit(125);
    }

    struct sigaction child_signal_action {};
    child_signal_action.sa_handler = SIG_DFL;
    ::sigemptyset(&child_signal_action.sa_mask);
    if (::sigaction(SIGCHLD, &child_signal_action, nullptr) < 0) {
        const SupervisorStart start{-1, errno};
        (void)write_all(control_pipe[1], &start, sizeof(start));
        _exit(125);
    }

    const pid_t worker = ::fork();
    if (worker < 0) {
        const SupervisorStart start{-1, errno};
        (void)write_all(control_pipe[1], &start, sizeof(start));
        _exit(125);
    }
    if (worker == 0) {
        execute_worker(
            stdout_pipe,
            stderr_pipe,
            launch_pipe,
            control_pipe,
            working_directory,
            arguments,
            environment,
            descriptor_limit
        );
    }

    int setup_error = 0;
    if (::setpgid(worker, worker) < 0 && errno != EACCES && errno != ESRCH) {
        setup_error = errno;
        (void)::kill(worker, SIGKILL);
        int ignored_status = 0;
        while (::waitpid(worker, &ignored_status, 0) < 0 && errno == EINTR) {
        }
    }

    const SupervisorStart start{
        setup_error == 0 ? worker : -1,
        setup_error
    };
    if (!write_all(control_pipe[1], &start, sizeof(start))) {
        (void)::kill(-worker, SIGKILL);
        (void)::kill(worker, SIGKILL);
        int ignored_status = 0;
        while (::waitpid(worker, &ignored_status, 0) < 0 && errno == EINTR) {
        }
        _exit(125);
    }

    close_if_open(stdout_pipe[1]);
    close_if_open(stderr_pipe[1]);
    close_if_open(launch_pipe[1]);

    if (setup_error != 0) {
        _exit(125);
    }

    int worker_status = 0;
    int wait_error = 0;
    while (::waitpid(worker, &worker_status, 0) < 0) {
        if (errno == EINTR) {
            continue;
        }
        wait_error = errno;
        break;
    }

    if (wait_error == 0) {
        while (true) {
            int descendant_status = 0;
            const pid_t descendant =
                ::waitpid(-worker, &descendant_status, 0);
            if (descendant > 0) {
                continue;
            }
            if (descendant < 0 && errno == EINTR) {
                continue;
            }
            if (descendant < 0 && errno != ECHILD) {
                wait_error = errno;
            }
            break;
        }
    }

    const SupervisorFinish finish{worker_status, wait_error};
    (void)write_all(control_pipe[1], &finish, sizeof(finish));
    _exit(wait_error == 0 ? 0 : 125);
}

class SupervisorGuard {
public:
    explicit SupervisorGuard(pid_t supervisor) noexcept
        : supervisor_(supervisor) {}

    ~SupervisorGuard() {
        if (supervisor_ > 0) {
            if (process_group_ > 0) {
                (void)::kill(-process_group_, SIGKILL);
            }
            (void)::kill(supervisor_, SIGKILL);
            (void)wait();
        }
    }

    void set_process_group(pid_t process_group) noexcept {
        process_group_ = process_group;
    }

    [[nodiscard]] int wait() noexcept {
        if (supervisor_ <= 0) {
            return 0;
        }
        int status = 0;
        while (::waitpid(supervisor_, &status, 0) < 0) {
            if (errno == EINTR) {
                continue;
            }
            const int error = errno;
            supervisor_ = -1;
            return error == ECHILD ? 0 : error;
        }
        supervisor_ = -1;
        return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : ECHILD;
    }

private:
    pid_t supervisor_;
    pid_t process_group_ = -1;
};

struct CapturedStream {
    FileDescriptor descriptor;
    std::vector<std::byte> bytes;
    std::size_t limit = 0;
    bool eof = false;
};

[[nodiscard]] bool drain_stream(CapturedStream& stream) {
    std::array<std::byte, 8192> buffer{};
    bool exceeded_limit = false;

    while (true) {
        const ssize_t count =
            ::read(stream.descriptor.get(), buffer.data(), buffer.size());
        if (count == 0) {
            stream.eof = true;
            stream.descriptor.reset();
            return exceeded_limit;
        }
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return exceeded_limit;
            }
            const int error = errno;
            throw EnvironmentError(
                error_kind_from_errno(error),
                "Unable to read process output"
            );
        }

        const std::size_t received = static_cast<std::size_t>(count);
        const std::size_t available = stream.limit - stream.bytes.size();
        const std::size_t captured = std::min(received, available);
        stream.bytes.insert(
            stream.bytes.end(),
            buffer.begin(),
            buffer.begin() + static_cast<std::ptrdiff_t>(captured)
        );
        if (captured < received) {
            exceeded_limit = true;
            return exceeded_limit;
        }
    }
}

void begin_termination(
    pid_t process_group,
    bool& termination_started,
    bool& kill_sent,
    std::chrono::steady_clock::time_point& kill_deadline
) noexcept {
    if (termination_started) {
        return;
    }
    termination_started = true;
    (void)::kill(-process_group, SIGTERM);
    kill_deadline = std::chrono::steady_clock::now() + kTerminationGrace;
    kill_sent = false;
}

[[nodiscard]] int poll_timeout_ms(
    std::chrono::steady_clock::time_point now,
    bool termination_started,
    bool kill_sent,
    std::chrono::steady_clock::time_point deadline,
    std::chrono::steady_clock::time_point kill_deadline
) noexcept {
    auto wait_until = now + std::chrono::milliseconds(50);
    if (!termination_started && deadline < wait_until) {
        wait_until = deadline;
    } else if (termination_started && !kill_sent && kill_deadline < wait_until) {
        wait_until = kill_deadline;
    }
    if (wait_until <= now) {
        return 0;
    }
    const auto duration =
        std::chrono::duration_cast<std::chrono::milliseconds>(wait_until - now);
    return static_cast<int>(duration.count());
}

[[nodiscard]] bool read_control_record(
    int descriptor,
    std::vector<std::byte>& pending,
    bool& eof,
    SupervisorFinish& finish,
    bool& received
) {
    std::array<std::byte, 128> buffer{};
    while (true) {
        const ssize_t count =
            ::read(descriptor, buffer.data(), buffer.size());
        if (count == 0) {
            eof = true;
            break;
        }
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            return false;
        }
        pending.insert(
            pending.end(),
            buffer.begin(),
            buffer.begin() + count
        );
        if (pending.size() > sizeof(SupervisorFinish)) {
            return false;
        }
    }

    if (pending.size() == sizeof(SupervisorFinish)) {
        std::memcpy(&finish, pending.data(), sizeof(finish));
        received = true;
    }
    return true;
}

[[nodiscard]] bool read_launch_error(
    int descriptor,
    std::array<std::byte, sizeof(int)>& pending,
    std::size_t& pending_size,
    bool& eof,
    int& error_number
) {
    std::array<std::byte, 32> buffer{};
    while (true) {
        const ssize_t count =
            ::read(descriptor, buffer.data(), buffer.size());
        if (count == 0) {
            eof = true;
            break;
        }
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            return false;
        }
        const std::size_t received = static_cast<std::size_t>(count);
        if (received > pending.size() - pending_size) {
            return false;
        }
        std::memcpy(
            pending.data() + pending_size,
            buffer.data(),
            received
        );
        pending_size += received;
        if (pending_size == sizeof(int)) {
            std::memcpy(&error_number, pending.data(), sizeof(error_number));
        }
    }
    return pending_size == 0 || pending_size == sizeof(int);
}

} // namespace

ProcessResult NativeEnvironment::run_process_linux(
    const ProcessRequest& request,
    const std::filesystem::path& workspace_root,
    const std::vector<std::filesystem::path>& executable_allowlist,
    const std::vector<std::string>& environment_variable_allowlist
) const {
    if (
        request.executable.empty() ||
        request.executable.find('\0') != std::string::npos
    ) {
        throw_error(
            EnvironmentErrorKind::InvalidArgument,
            "Executable must be a non-empty path"
        );
    }

    const std::filesystem::path requested_executable(request.executable);
    if (!requested_executable.is_absolute()) {
        throw_error(
            EnvironmentErrorKind::InvalidArgument,
            "Executable path must be absolute"
        );
    }

    std::error_code filesystem_error;
    const auto executable =
        std::filesystem::canonical(requested_executable, filesystem_error);
    if (filesystem_error) {
        throw EnvironmentError(
            error_kind_from_filesystem_error(filesystem_error),
            "Unable to resolve executable"
        );
    }
    if (
        std::find(
            executable_allowlist.begin(),
            executable_allowlist.end(),
            executable
        ) == executable_allowlist.end()
    ) {
        throw_error(
            EnvironmentErrorKind::PermissionDenied,
            "Executable is not allowlisted"
        );
    }

    for (const auto& argument : request.arguments) {
        if (argument.find('\0') != std::string::npos) {
            throw_error(
                EnvironmentErrorKind::InvalidArgument,
                "Process arguments cannot contain NUL bytes"
            );
        }
    }

    std::chrono::milliseconds timeout = request.timeout;
    if (timeout.count() == 0) {
        timeout = kDefaultTimeout;
    }
    if (timeout.count() < 0 || timeout > kMaxTimeout) {
        throw_error(
            EnvironmentErrorKind::InvalidArgument,
            "Process timeout must be greater than zero and at most 60 seconds"
        );
    }
    if (
        request.stdout_limit_bytes > kMaxOutputBytes ||
        request.stderr_limit_bytes > kMaxOutputBytes
    ) {
        throw_error(
            EnvironmentErrorKind::InvalidArgument,
            "Process output limits cannot exceed 1 MiB per stream"
        );
    }

    std::vector<std::string> argument_storage;
    argument_storage.reserve(request.arguments.size() + 1);
    argument_storage.push_back(executable.string());
    argument_storage.insert(
        argument_storage.end(),
        request.arguments.begin(),
        request.arguments.end()
    );
    std::vector<char*> arguments;
    arguments.reserve(argument_storage.size() + 1);
    for (auto& argument : argument_storage) {
        arguments.push_back(argument.data());
    }
    arguments.push_back(nullptr);

    std::vector<std::string> environment_storage;
    environment_storage.reserve(environment_variable_allowlist.size());
    for (const auto& variable : environment_variable_allowlist) {
        const char* value = std::getenv(variable.c_str());
        if (value != nullptr) {
            environment_storage.push_back(variable + "=" + value);
        }
    }
    std::vector<char*> environment;
    environment.reserve(environment_storage.size() + 1);
    for (auto& entry : environment_storage) {
        environment.push_back(entry.data());
    }
    environment.push_back(nullptr);

    Pipe stdout_pipe = make_pipe();
    Pipe stderr_pipe = make_pipe();
    Pipe launch_pipe = make_pipe();
    Pipe control_pipe = make_pipe();

    const long descriptor_limit = ::sysconf(_SC_OPEN_MAX);
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    const pid_t supervisor = ::fork();
    if (supervisor < 0) {
        const int error = errno;
        throw EnvironmentError(
            error_kind_from_errno(error),
            "Unable to start process supervisor"
        );
    }
    if (supervisor == 0) {
        const int stdout_descriptors[] = {
            stdout_pipe.read_end.get(),
            stdout_pipe.write_end.get()
        };
        const int stderr_descriptors[] = {
            stderr_pipe.read_end.get(),
            stderr_pipe.write_end.get()
        };
        const int launch_descriptors[] = {
            launch_pipe.read_end.get(),
            launch_pipe.write_end.get()
        };
        const int control_descriptors[] = {
            control_pipe.read_end.get(),
            control_pipe.write_end.get()
        };
        supervisor_process(
            stdout_descriptors,
            stderr_descriptors,
            launch_descriptors,
            control_descriptors,
            workspace_root.c_str(),
            arguments.data(),
            environment.data(),
            descriptor_limit
        );
    }

    SupervisorGuard supervisor_guard(supervisor);
    stdout_pipe.write_end.reset();
    stderr_pipe.write_end.reset();
    launch_pipe.write_end.reset();
    control_pipe.write_end.reset();

    SupervisorStart start{};
    if (!read_exact(control_pipe.read_end.get(), &start, sizeof(start))) {
        throw_error(
            EnvironmentErrorKind::ExecutionFailed,
            "Process supervisor failed to start"
        );
    }
    if (start.error_number != 0 || start.process_group <= 0) {
        (void)supervisor_guard.wait();
        throw_error(
            error_kind_from_errno(start.error_number),
            "Unable to create process group"
        );
    }
    supervisor_guard.set_process_group(start.process_group);

    CapturedStream stdout_stream{
        std::move(stdout_pipe.read_end),
        {},
        request.stdout_limit_bytes,
        false
    };
    CapturedStream stderr_stream{
        std::move(stderr_pipe.read_end),
        {},
        request.stderr_limit_bytes,
        false
    };

    set_nonblocking(stdout_stream.descriptor.get());
    set_nonblocking(stderr_stream.descriptor.get());
    set_nonblocking(launch_pipe.read_end.get());
    set_nonblocking(control_pipe.read_end.get());

    std::array<std::byte, sizeof(int)> launch_error_buffer{};
    std::size_t launch_error_size = 0;
    bool launch_pipe_eof = false;
    bool control_pipe_eof = false;
    bool completion_received = false;
    bool control_protocol_error = false;
    bool launch_protocol_error = false;
    int launch_error = 0;
    SupervisorFinish completion{};
    std::vector<std::byte> control_buffer;

    bool termination_started = false;
    bool kill_sent = false;
    bool output_was_truncated = false;
    auto kill_deadline = std::chrono::steady_clock::time_point::max();
    std::optional<ProcessStopReason> forced_reason;

    const auto request_termination =
        [&](ProcessStopReason reason, bool set_reason) {
            if (!termination_started) {
                if (set_reason) {
                    forced_reason = reason;
                }
                begin_termination(
                    start.process_group,
                    termination_started,
                    kill_sent,
                    kill_deadline
                );
            }
        };

    bool done = false;
    while (!done) {
        auto now = std::chrono::steady_clock::now();
        if (!termination_started && now >= deadline) {
            request_termination(ProcessStopReason::TimedOut, true);
        }
        if (
            termination_started &&
            !kill_sent &&
            now >= kill_deadline
        ) {
            (void)::kill(-start.process_group, SIGKILL);
            kill_sent = true;
        }

        pollfd descriptors[] = {
            {stdout_stream.descriptor.get(), POLLIN | POLLHUP, 0},
            {stderr_stream.descriptor.get(), POLLIN | POLLHUP, 0},
            {launch_pipe.read_end.get(), POLLIN | POLLHUP, 0},
            {control_pipe.read_end.get(), POLLIN | POLLHUP, 0}
        };
        const int poll_result = ::poll(
            descriptors,
            sizeof(descriptors) / sizeof(descriptors[0]),
            poll_timeout_ms(
                now,
                termination_started,
                kill_sent,
                deadline,
                kill_deadline
            )
        );
        if (poll_result < 0) {
            if (errno == EINTR) {
                continue;
            }
            throw EnvironmentError(
                error_kind_from_errno(errno),
                "Unable to monitor process"
            );
        }

        bool output_limit_reached = false;
        if (
            descriptors[0].revents != 0 &&
            !stdout_stream.eof
        ) {
            output_limit_reached |= drain_stream(stdout_stream);
        }
        if (
            descriptors[1].revents != 0 &&
            !stderr_stream.eof
        ) {
            output_limit_reached |= drain_stream(stderr_stream);
        }
        if (
            descriptors[2].revents != 0 &&
            !launch_pipe_eof
        ) {
            if (!read_launch_error(
                    launch_pipe.read_end.get(),
                    launch_error_buffer,
                    launch_error_size,
                    launch_pipe_eof,
                    launch_error
                )) {
                launch_protocol_error = true;
                launch_pipe_eof = true;
            }
            if (launch_pipe_eof) {
                launch_pipe.read_end.reset();
                if (launch_error_size != 0) {
                    launch_protocol_error = launch_error_size != sizeof(int);
                    if (!termination_started) {
                        request_termination(ProcessStopReason::Exited, false);
                    }
                }
            }
        }

        if (
            descriptors[3].revents != 0 &&
            !control_pipe_eof
        ) {
            if (!read_control_record(
                    control_pipe.read_end.get(),
                    control_buffer,
                    control_pipe_eof,
                    completion,
                    completion_received
                )) {
                control_protocol_error = true;
                control_pipe_eof = true;
            }
            if (control_pipe_eof) {
                control_pipe.read_end.reset();
                if (!completion_received) {
                    control_protocol_error = true;
                }
            }
        }

        if (completion_received) {
            if (!stdout_stream.eof) {
                output_limit_reached |= drain_stream(stdout_stream);
                stdout_stream.descriptor.reset();
                stdout_stream.eof = true;
            }
            if (!stderr_stream.eof) {
                output_limit_reached |= drain_stream(stderr_stream);
                stderr_stream.descriptor.reset();
                stderr_stream.eof = true;
            }
        }

        if (output_limit_reached && !termination_started) {
            now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                request_termination(ProcessStopReason::TimedOut, true);
            } else {
                request_termination(ProcessStopReason::OutputLimit, true);
            }
        }
        output_was_truncated |= output_limit_reached;

        if (
            control_protocol_error ||
            launch_protocol_error
        ) {
            request_termination(ProcessStopReason::Exited, false);
        }

        if (control_pipe_eof && !completion_received) {
            (void)::kill(-start.process_group, SIGKILL);
            kill_sent = true;
            if (!stdout_stream.eof) {
                (void)drain_stream(stdout_stream);
                stdout_stream.descriptor.reset();
                stdout_stream.eof = true;
            }
            if (!stderr_stream.eof) {
                (void)drain_stream(stderr_stream);
                stderr_stream.descriptor.reset();
                stderr_stream.eof = true;
            }
            if (!launch_pipe_eof) {
                launch_pipe.read_end.reset();
                launch_pipe_eof = true;
            }
        }

        done =
            stdout_stream.eof &&
            stderr_stream.eof &&
            launch_pipe_eof &&
            (completion_received || control_pipe_eof);
    }

    const int supervisor_error = supervisor_guard.wait();
    if (
        supervisor_error != 0 ||
        control_protocol_error ||
        launch_protocol_error ||
        (completion_received && completion.error_number != 0)
    ) {
        (void)::kill(-start.process_group, SIGKILL);
        throw_error(
            EnvironmentErrorKind::ExecutionFailed,
            "Process supervisor failed"
        );
    }
    if (launch_error != 0) {
        throw_error(
            EnvironmentErrorKind::ExecutionFailed,
            "Unable to launch process"
        );
    }

    ProcessResult result;
    result.stdout_bytes = std::move(stdout_stream.bytes);
    result.stderr_bytes = std::move(stderr_stream.bytes);
    result.truncated = output_was_truncated;

    if (forced_reason.has_value()) {
        result.stop_reason = *forced_reason;
        if (WIFSIGNALED(completion.process_status)) {
            result.signal_number = WTERMSIG(completion.process_status);
        }
        return result;
    }

    if (WIFEXITED(completion.process_status)) {
        result.stop_reason = ProcessStopReason::Exited;
        result.exit_code = WEXITSTATUS(completion.process_status);
        return result;
    }
    if (WIFSIGNALED(completion.process_status)) {
        result.stop_reason = ProcessStopReason::Signaled;
        result.signal_number = WTERMSIG(completion.process_status);
        return result;
    }

    throw_error(
        EnvironmentErrorKind::ExecutionFailed,
        "Process ended with an unrecognized status"
    );
}

} // namespace ogk::env
