#include <ogk/env/native_environment.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winternl.h>
#endif

namespace ogk::env {
namespace {

[[noreturn]] void throw_error(
    EnvironmentErrorKind kind,
    const char* message
) {
    throw EnvironmentError(kind, message);
}

#if !defined(_WIN32)
[[nodiscard]] EnvironmentErrorKind error_kind_from_errno(int error) {
    if (error == ENOENT) {
        return EnvironmentErrorKind::NotFound;
    }
    if (error == EACCES || error == EPERM || error == ELOOP) {
        return EnvironmentErrorKind::PermissionDenied;
    }
    return EnvironmentErrorKind::ExecutionFailed;
}
#endif

[[nodiscard]] EnvironmentErrorKind error_kind_from_filesystem_error(
    const std::error_code& error
) {
    if (error == std::errc::no_such_file_or_directory) {
        return EnvironmentErrorKind::NotFound;
    }
    if (error == std::errc::permission_denied) {
        return EnvironmentErrorKind::PermissionDenied;
    }
    if (error == std::errc::invalid_argument) {
        return EnvironmentErrorKind::InvalidArgument;
    }
    if (error == std::errc::not_a_directory) {
        return EnvironmentErrorKind::InvalidArgument;
    }
    return EnvironmentErrorKind::ExecutionFailed;
}

[[nodiscard]] bool is_valid_utf8(const std::string& value) noexcept {
    const auto* bytes =
        reinterpret_cast<const unsigned char*>(value.data());
    std::size_t index = 0;

    while (index < value.size()) {
        const unsigned char first = bytes[index];
        if (first <= 0x7F) {
            ++index;
            continue;
        }

        std::size_t continuation_count = 0;
        std::uint32_t code_point = 0;
        if (first >= 0xC2 && first <= 0xDF) {
            continuation_count = 1;
            code_point = first & 0x1F;
        } else if (first >= 0xE0 && first <= 0xEF) {
            continuation_count = 2;
            code_point = first & 0x0F;
        } else if (first >= 0xF0 && first <= 0xF4) {
            continuation_count = 3;
            code_point = first & 0x07;
        } else {
            return false;
        }

        if (value.size() - index <= continuation_count) {
            return false;
        }

        for (std::size_t offset = 1; offset <= continuation_count; ++offset) {
            const unsigned char next = bytes[index + offset];
            if ((next & 0xC0) != 0x80) {
                return false;
            }
            code_point = (code_point << 6) | (next & 0x3F);
        }

        if (
            (continuation_count == 1 && code_point < 0x80) ||
            (continuation_count == 2 && code_point < 0x800) ||
            (continuation_count == 3 && code_point < 0x10000) ||
            (code_point >= 0xD800 && code_point <= 0xDFFF) ||
            code_point > 0x10FFFF
        ) {
            return false;
        }

        index += continuation_count + 1;
    }

    return true;
}

[[nodiscard]] std::vector<std::filesystem::path> validate_relative_path(
    std::string_view path
) {
    if (path.empty() || path.find('\0') != std::string_view::npos) {
        throw_error(
            EnvironmentErrorKind::InvalidArgument,
            "Path must be a non-empty relative path"
        );
    }

    const std::filesystem::path relative =
        std::filesystem::u8path(path.begin(), path.end());
    if (
        relative.is_absolute() ||
        relative.has_root_name() ||
        relative.has_root_directory()
    ) {
        throw_error(
            EnvironmentErrorKind::InvalidArgument,
            "Absolute paths are not allowed"
        );
    }

    std::vector<std::filesystem::path> components;
    for (const auto& component : relative) {
        if (component == "..") {
            throw_error(
                EnvironmentErrorKind::PermissionDenied,
                "Parent-directory traversal is not allowed"
            );
        }
        if (component.empty() || component == ".") {
            continue;
        }
        components.push_back(component);
    }

    if (components.empty()) {
        throw_error(
            EnvironmentErrorKind::InvalidArgument,
            "Path must identify a file"
        );
    }
    return components;
}

#if defined(__linux__)

class FileDescriptor {
public:
    explicit FileDescriptor(int descriptor = -1) noexcept
        : descriptor_(descriptor) {}

    ~FileDescriptor() {
        if (descriptor_ >= 0) {
            ::close(descriptor_);
        }
    }

    FileDescriptor(const FileDescriptor&) = delete;
    FileDescriptor& operator=(const FileDescriptor&) = delete;

    FileDescriptor(FileDescriptor&& other) noexcept
        : descriptor_(std::exchange(other.descriptor_, -1)) {}

    FileDescriptor& operator=(FileDescriptor&& other) noexcept {
        if (this != &other) {
            if (descriptor_ >= 0) {
                ::close(descriptor_);
            }
            descriptor_ = std::exchange(other.descriptor_, -1);
        }
        return *this;
    }

    [[nodiscard]] int get() const noexcept {
        return descriptor_;
    }

private:
    int descriptor_;
};

[[nodiscard]] std::string component_string(
    const std::filesystem::path& component
) {
    return component.string();
}

[[nodiscard]] FileDescriptor open_linux_workspace_root(
    const std::filesystem::path& workspace_root
) {
    FileDescriptor current(::open(
        "/",
        O_RDONLY | O_DIRECTORY | O_CLOEXEC
    ));
    if (current.get() < 0) {
        const int error = errno;
        throw EnvironmentError(
            error_kind_from_errno(error),
            "Unable to open filesystem root"
        );
    }

    for (const auto& component : workspace_root.relative_path()) {
        if (component.empty() || component == ".") {
            continue;
        }
        if (component == "..") {
            throw_error(
                EnvironmentErrorKind::InvalidArgument,
                "Canonical workspace root contains parent traversal"
            );
        }

        const std::string name = component_string(component);
        const int next = ::openat(
            current.get(),
            name.c_str(),
            O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC
        );
        if (next < 0) {
            const int error = errno;
            EnvironmentErrorKind kind = error_kind_from_errno(error);
            if (error == ENOTDIR) {
                struct stat status {};
                if (
                    ::fstatat(
                        current.get(),
                        name.c_str(),
                        &status,
                        AT_SYMLINK_NOFOLLOW
                    ) == 0 &&
                    S_ISLNK(status.st_mode)
                ) {
                    kind = EnvironmentErrorKind::PermissionDenied;
                }
            }
            throw EnvironmentError(
                kind,
                "Unable to securely open workspace root"
            );
        }
        current = FileDescriptor(next);
    }
    return current;
}

[[nodiscard]] FileDescriptor open_parent_directory(
    int root_descriptor,
    const std::vector<std::filesystem::path>& components
) {
    FileDescriptor current(::fcntl(root_descriptor, F_DUPFD_CLOEXEC, 0));
    if (current.get() < 0) {
        const int error = errno;
        throw EnvironmentError(
            error_kind_from_errno(error),
            "Unable to access workspace root"
        );
    }

    for (std::size_t index = 0; index + 1 < components.size(); ++index) {
        const std::string name = component_string(components[index]);
        const int next = ::openat(
            current.get(),
            name.c_str(),
            O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC
        );
        if (next < 0) {
            const int error = errno;
            EnvironmentErrorKind kind = error_kind_from_errno(error);
            if (error == ENOTDIR) {
                struct stat status {};
                if (
                    ::fstatat(
                        current.get(),
                        name.c_str(),
                        &status,
                        AT_SYMLINK_NOFOLLOW
                    ) == 0 &&
                    S_ISLNK(status.st_mode)
                ) {
                    kind = EnvironmentErrorKind::PermissionDenied;
                }
            }
            throw EnvironmentError(
                kind,
                "Unable to access path component"
            );
        }
        current = FileDescriptor(next);
    }
    return current;
}

[[nodiscard]] std::vector<std::byte> read_file_linux(
    int root_descriptor,
    const std::vector<std::filesystem::path>& components
) {
    FileDescriptor parent =
        open_parent_directory(root_descriptor, components);
    const std::string name = component_string(components.back());
    FileDescriptor file(::openat(
        parent.get(),
        name.c_str(),
        O_RDONLY | O_NOFOLLOW | O_CLOEXEC
    ));
    if (file.get() < 0) {
        const int error = errno;
        throw EnvironmentError(
            error_kind_from_errno(error),
            "Unable to open file"
        );
    }

    std::vector<std::byte> contents;
    std::array<std::byte, 8192> buffer{};
    while (true) {
        const ssize_t count = ::read(file.get(), buffer.data(), buffer.size());
        if (count == 0) {
            break;
        }
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            const int error = errno;
            throw EnvironmentError(
                error_kind_from_errno(error),
                "Unable to read file"
            );
        }
        contents.insert(
            contents.end(),
            buffer.begin(),
            buffer.begin() + count
        );
    }
    return contents;
}

void write_file_linux(
    int root_descriptor,
    const std::vector<std::filesystem::path>& components,
    std::string_view content,
    bool overwrite
) {
    FileDescriptor parent =
        open_parent_directory(root_descriptor, components);
    const std::string name = component_string(components.back());
    const int flags = O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC |
        (overwrite ? O_TRUNC : O_EXCL);
    FileDescriptor file(::openat(parent.get(), name.c_str(), flags, 0666));
    if (file.get() < 0) {
        const int error = errno;
        throw EnvironmentError(
            error_kind_from_errno(error),
            error == EEXIST
                ? "File already exists"
                : "Unable to create file"
        );
    }

    std::size_t written = 0;
    while (written < content.size()) {
        const std::size_t remaining = content.size() - written;
        const std::size_t chunk_size =
            std::min(remaining, static_cast<std::size_t>(
                std::numeric_limits<ssize_t>::max()
            ));
        const ssize_t count = ::write(
            file.get(),
            content.data() + written,
            chunk_size
        );
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            const int error = errno;
            throw EnvironmentError(
                error_kind_from_errno(error),
                "Unable to write file"
            );
        }
        if (count == 0) {
            throw_error(
                EnvironmentErrorKind::ExecutionFailed,
                "Unable to complete file write"
            );
        }
        written += static_cast<std::size_t>(count);
    }
}

#elif defined(_WIN32)

class WindowsHandle {
public:
    explicit WindowsHandle(HANDLE value = INVALID_HANDLE_VALUE) noexcept
        : value_(value) {}

    ~WindowsHandle() {
        reset();
    }

    WindowsHandle(const WindowsHandle&) = delete;
    WindowsHandle& operator=(const WindowsHandle&) = delete;

    WindowsHandle(WindowsHandle&& other) noexcept
        : value_(std::exchange(other.value_, INVALID_HANDLE_VALUE)) {}

    WindowsHandle& operator=(WindowsHandle&& other) noexcept {
        if (this != &other) {
            reset();
            value_ = std::exchange(other.value_, INVALID_HANDLE_VALUE);
        }
        return *this;
    }

    [[nodiscard]] HANDLE get() const noexcept {
        return value_;
    }

    void reset(HANDLE value = INVALID_HANDLE_VALUE) noexcept {
        if (value_ != INVALID_HANDLE_VALUE && value_ != nullptr) {
            ::CloseHandle(value_);
        }
        value_ = value;
    }

private:
    HANDLE value_;
};

[[nodiscard]] EnvironmentErrorKind error_kind_from_windows_error(
    DWORD error
) noexcept {
    if (
        error == ERROR_FILE_NOT_FOUND ||
        error == ERROR_PATH_NOT_FOUND ||
        error == ERROR_INVALID_DRIVE
    ) {
        return EnvironmentErrorKind::NotFound;
    }
    if (
        error == ERROR_ACCESS_DENIED ||
        error == ERROR_CANT_ACCESS_FILE ||
        error == ERROR_REPARSE_TAG_INVALID
    ) {
        return EnvironmentErrorKind::PermissionDenied;
    }
    if (
        error == ERROR_INVALID_PARAMETER ||
        error == ERROR_BAD_PATHNAME
    ) {
        return EnvironmentErrorKind::InvalidArgument;
    }
    return EnvironmentErrorKind::ExecutionFailed;
}

[[nodiscard]] DWORD windows_error_from_ntstatus(NTSTATUS status) noexcept {
    return ::RtlNtStatusToDosError(status);
}

[[noreturn]] void throw_windows_nt_error(
    NTSTATUS status,
    const char* message
) {
    throw EnvironmentError(
        error_kind_from_windows_error(windows_error_from_ntstatus(status)),
        message
    );
}

void verify_windows_handle(
    HANDLE handle,
    bool directory,
    bool workspace_root = false
) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!::GetFileInformationByHandle(handle, &info)) {
        const DWORD error = ::GetLastError();
        throw EnvironmentError(
            error_kind_from_windows_error(error),
            "Unable to inspect opened path"
        );
    }

    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        throw_error(
            EnvironmentErrorKind::PermissionDenied,
            "Symbolic links and reparse points are not allowed"
        );
    }
    if (
        ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory
    ) {
        throw_error(
            workspace_root
                ? EnvironmentErrorKind::InvalidArgument
                : EnvironmentErrorKind::ExecutionFailed,
            workspace_root
                ? "Workspace root must be a directory"
                : "Path component has an unexpected file type"
        );
    }
}

[[nodiscard]] WindowsHandle open_windows_relative(
    HANDLE parent,
    std::wstring_view component,
    ACCESS_MASK desired_access,
    ULONG disposition,
    ULONG options
) {
    if (
        component.empty() ||
        component.size() >
            (std::numeric_limits<USHORT>::max() - sizeof(wchar_t)) /
                sizeof(wchar_t)
    ) {
        throw_error(
            EnvironmentErrorKind::InvalidArgument,
            "Path component is invalid"
        );
    }

    std::wstring name(component);
    UNICODE_STRING object_name{};
    object_name.Buffer = name.data();
    object_name.Length = static_cast<USHORT>(
        name.size() * sizeof(wchar_t)
    );
    object_name.MaximumLength = static_cast<USHORT>(
        object_name.Length + sizeof(wchar_t)
    );

    OBJECT_ATTRIBUTES attributes{};
    attributes.Length = sizeof(attributes);
    attributes.RootDirectory = parent;
    attributes.ObjectName = &object_name;
    attributes.Attributes = OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE;

    IO_STATUS_BLOCK io_status{};
    HANDLE handle = INVALID_HANDLE_VALUE;
    // Resolve one component relative to an already verified parent handle.
    const NTSTATUS status = ::NtCreateFile(
        &handle,
        desired_access,
        &attributes,
        &io_status,
        nullptr,
        FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        disposition,
        options | FILE_OPEN_REPARSE_POINT |
            FILE_SYNCHRONOUS_IO_NONALERT,
        nullptr,
        0
    );
    if (status < 0) {
        throw_windows_nt_error(status, "Unable to open path component");
    }
    return WindowsHandle(handle);
}

[[nodiscard]] WindowsHandle open_windows_directory(
    HANDLE parent,
    const std::filesystem::path& component
) {
    WindowsHandle directory = open_windows_relative(
        parent,
        component.native(),
        FILE_READ_ATTRIBUTES | FILE_TRAVERSE | SYNCHRONIZE,
        FILE_OPEN,
        FILE_DIRECTORY_FILE
    );
    verify_windows_handle(directory.get(), true);
    return directory;
}

[[nodiscard]] WindowsHandle open_windows_parent_directory(
    HANDLE root_handle,
    const std::vector<std::filesystem::path>& components
) {
    HANDLE parent = root_handle;
    WindowsHandle current;
    for (std::size_t index = 0; index + 1 < components.size(); ++index) {
        current = open_windows_directory(parent, components[index]);
        parent = current.get();
    }
    return current;
}

[[nodiscard]] WindowsHandle open_windows_workspace_root(
    const std::filesystem::path& workspace_root
) {
    const std::filesystem::path volume_root = workspace_root.root_path();
    if (volume_root.empty()) {
        throw_error(
            EnvironmentErrorKind::InvalidArgument,
            "Workspace root must be absolute"
        );
    }

    WindowsHandle current(::CreateFileW(
        volume_root.c_str(),
        FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | FILE_TRAVERSE |
            SYNCHRONIZE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr
    ));
    if (current.get() == INVALID_HANDLE_VALUE) {
        const DWORD error = ::GetLastError();
        throw EnvironmentError(
            error_kind_from_windows_error(error),
            "Unable to open workspace volume root"
        );
    }
    verify_windows_handle(current.get(), true, true);

    const std::filesystem::path relative_root = workspace_root.relative_path();
    for (const auto& component : relative_root) {
        if (component.empty() || component == ".") {
            continue;
        }
        if (component == "..") {
            throw_error(
                EnvironmentErrorKind::InvalidArgument,
                "Canonical workspace root contains parent traversal"
            );
        }
        WindowsHandle next = open_windows_directory(current.get(), component);
        current = std::move(next);
    }
    return current;
}

[[nodiscard]] WindowsHandle open_windows_file(
    HANDLE root_handle,
    const std::vector<std::filesystem::path>& components,
    ACCESS_MASK desired_access,
    ULONG disposition
) {
    WindowsHandle parent =
        open_windows_parent_directory(root_handle, components);
    const HANDLE parent_handle =
        parent.get() == INVALID_HANDLE_VALUE ? root_handle : parent.get();
    WindowsHandle file = open_windows_relative(
        parent_handle,
        components.back().native(),
        desired_access | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
        disposition,
        0
    );
    verify_windows_handle(file.get(), false);
    return file;
}

[[nodiscard]] std::vector<std::byte> read_file_windows(HANDLE file) {
    std::vector<std::byte> contents;
    std::array<std::byte, 8192> buffer{};
    while (true) {
        DWORD count = 0;
        if (!::ReadFile(
                file,
                buffer.data(),
                static_cast<DWORD>(buffer.size()),
                &count,
                nullptr
            )) {
            const DWORD error = ::GetLastError();
            throw EnvironmentError(
                error_kind_from_windows_error(error),
                "Unable to read file"
            );
        }
        if (count == 0) {
            break;
        }
        contents.insert(
            contents.end(),
            buffer.begin(),
            buffer.begin() + count
        );
    }
    return contents;
}

void write_file_windows(
    HANDLE root_handle,
    const std::vector<std::filesystem::path>& components,
    std::string_view content,
    bool overwrite
) {
    WindowsHandle file = open_windows_file(
        root_handle,
        components,
        FILE_WRITE_DATA,
        overwrite ? FILE_OPEN_IF : FILE_CREATE
    );

    LARGE_INTEGER beginning{};
    if (
        !::SetFilePointerEx(file.get(), beginning, nullptr, FILE_BEGIN) ||
        !::SetEndOfFile(file.get())
    ) {
        const DWORD error = ::GetLastError();
        throw EnvironmentError(
            error_kind_from_windows_error(error),
            "Unable to truncate file"
        );
    }

    std::size_t written = 0;
    while (written < content.size()) {
        const DWORD chunk_size = static_cast<DWORD>(std::min(
            content.size() - written,
            static_cast<std::size_t>(std::numeric_limits<DWORD>::max())
        ));
        DWORD count = 0;
        if (!::WriteFile(
                file.get(),
                content.data() + written,
                chunk_size,
                &count,
                nullptr
            )) {
            const DWORD error = ::GetLastError();
            throw EnvironmentError(
                error_kind_from_windows_error(error),
                "Unable to write file"
            );
        }
        if (count == 0) {
            throw_error(
                EnvironmentErrorKind::ExecutionFailed,
                "Unable to complete file write"
            );
        }
        written += count;
    }
}

#else

[[nodiscard]] std::filesystem::path validate_portable_path(
    const std::filesystem::path& workspace_root,
    const std::vector<std::filesystem::path>& components,
    bool allow_missing_final
) {
    std::filesystem::path candidate = workspace_root;
    for (std::size_t index = 0; index < components.size(); ++index) {
        candidate /= components[index];
        std::error_code error;
        const auto status = std::filesystem::symlink_status(candidate, error);
        if (error) {
            const bool final_component = index + 1 == components.size();
            if (
                allow_missing_final &&
                final_component &&
                error == std::errc::no_such_file_or_directory
            ) {
                continue;
            }
            throw_error(
                error == std::errc::no_such_file_or_directory
                    ? EnvironmentErrorKind::NotFound
                    : EnvironmentErrorKind::ExecutionFailed,
                "Unable to inspect path"
            );
        }
        if (std::filesystem::is_symlink(status)) {
            throw_error(
                EnvironmentErrorKind::PermissionDenied,
                "Symbolic links are not allowed"
            );
        }
    }
    return candidate;
}

[[nodiscard]] std::vector<std::byte> read_file_portable(
    const std::filesystem::path& path
) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw_error(
            EnvironmentErrorKind::ExecutionFailed,
            "Unable to open file"
        );
    }
    std::vector<std::byte> contents;
    char buffer[8192];
    while (input.read(buffer, sizeof(buffer)) || input.gcount() > 0) {
        const auto count = static_cast<std::size_t>(input.gcount());
        for (std::size_t index = 0; index < count; ++index) {
            contents.push_back(
                static_cast<std::byte>(
                    static_cast<unsigned char>(buffer[index])
                )
            );
        }
    }
    if (!input.eof()) {
        throw_error(
            EnvironmentErrorKind::ExecutionFailed,
            "Unable to read file"
        );
    }
    return contents;
}

void write_file_portable(
    const std::filesystem::path& path,
    std::string_view content,
    bool overwrite
) {
    const char* mode = overwrite ? "wb" : "wbx";
    std::FILE* output = std::fopen(path.c_str(), mode);
    if (output == nullptr) {
        const int error = errno;
        throw EnvironmentError(
            error_kind_from_errno(error),
            error == EEXIST
                ? "File already exists"
                : "Unable to create file"
        );
    }

    std::size_t written = 0;
    while (written < content.size()) {
        const std::size_t count = std::fwrite(
            content.data() + written,
            1,
            content.size() - written,
            output
        );
        if (count == 0) {
            std::fclose(output);
            throw_error(
                EnvironmentErrorKind::ExecutionFailed,
                "Unable to write file"
            );
        }
        written += count;
    }

    if (std::fclose(output) != 0) {
        throw_error(
            EnvironmentErrorKind::ExecutionFailed,
            "Unable to complete file write"
        );
    }
}

#endif

} // namespace

struct NativeEnvironment::Impl {
    std::filesystem::path workspace_root;
    std::vector<std::filesystem::path> executable_allowlist;
    std::vector<std::string> environment_variable_allowlist;
#if defined(__linux__)
    FileDescriptor root_descriptor;
#elif defined(_WIN32)
    WindowsHandle root_handle;
#endif
};

NativeEnvironment::NativeEnvironment(
    std::filesystem::path workspace_root,
    std::vector<std::filesystem::path> executable_allowlist,
    std::vector<std::string> environment_variable_allowlist
) : impl_(std::make_unique<Impl>()) {
    std::error_code error;
    impl_->workspace_root = std::filesystem::canonical(workspace_root, error);
    if (error) {
        throw EnvironmentError(
            error_kind_from_filesystem_error(error),
            "Unable to resolve workspace root"
        );
    }

    error.clear();
    const bool workspace_is_directory =
        std::filesystem::is_directory(impl_->workspace_root, error);
    if (error) {
        throw EnvironmentError(
            error_kind_from_filesystem_error(error),
            "Unable to inspect workspace root"
        );
    }
    if (!workspace_is_directory) {
        throw EnvironmentError(
            EnvironmentErrorKind::InvalidArgument,
            "Workspace root must be a directory"
        );
    }

    impl_->executable_allowlist.reserve(executable_allowlist.size());
    for (const auto& executable : executable_allowlist) {
        if (!executable.is_absolute()) {
            throw_error(
                EnvironmentErrorKind::InvalidArgument,
                "Executable allowlist paths must be absolute"
            );
        }
        const auto canonical_executable =
            std::filesystem::canonical(executable, error);
        if (error || canonical_executable != executable) {
            throw_error(
                EnvironmentErrorKind::InvalidArgument,
                "Executable allowlist paths must be canonical existing paths"
            );
        }
        impl_->executable_allowlist.push_back(canonical_executable);
    }

    for (const auto& variable : environment_variable_allowlist) {
        if (
            variable.empty() ||
            variable.find('=') != std::string::npos ||
            variable.find('\0') != std::string::npos
        ) {
            throw_error(
                EnvironmentErrorKind::InvalidArgument,
                "Environment-variable allowlist contains an invalid name"
            );
        }
    }
    impl_->environment_variable_allowlist =
        std::move(environment_variable_allowlist);

#if defined(__linux__)
    impl_->root_descriptor =
        open_linux_workspace_root(impl_->workspace_root);
#elif defined(_WIN32)
    impl_->root_handle = open_windows_workspace_root(impl_->workspace_root);
#endif
}

NativeEnvironment::~NativeEnvironment() = default;

std::string NativeEnvironment::read_text(std::string_view path) {
    const auto components = validate_relative_path(path);
#if defined(__linux__)
    const auto bytes = read_file_linux(
        impl_->root_descriptor.get(),
        components
    );
    std::string content;
    content.reserve(bytes.size());
    for (const std::byte value : bytes) {
        content.push_back(static_cast<char>(std::to_integer<unsigned char>(value)));
    }
#elif defined(_WIN32)
    WindowsHandle file = open_windows_file(
        impl_->root_handle.get(),
        components,
        FILE_READ_DATA,
        FILE_OPEN
    );
    const auto bytes = read_file_windows(file.get());
    std::string content;
    content.reserve(bytes.size());
    for (const std::byte value : bytes) {
        content.push_back(static_cast<char>(std::to_integer<unsigned char>(value)));
    }
#else
    const auto resolved = validate_portable_path(
        impl_->workspace_root,
        components,
        false
    );
    const auto bytes = read_file_portable(resolved);
    std::string content;
    content.reserve(bytes.size());
    for (const std::byte value : bytes) {
        content.push_back(static_cast<char>(std::to_integer<unsigned char>(value)));
    }
#endif
    if (!is_valid_utf8(content)) {
        throw_error(
            EnvironmentErrorKind::ExecutionFailed,
            "File content is not valid UTF-8"
        );
    }
    return content;
}

void NativeEnvironment::write_text(
    std::string_view path,
    std::string_view content,
    bool overwrite
) {
    const auto components = validate_relative_path(path);
#if defined(__linux__)
    write_file_linux(
        impl_->root_descriptor.get(),
        components,
        content,
        overwrite
    );
#elif defined(_WIN32)
    write_file_windows(
        impl_->root_handle.get(),
        components,
        content,
        overwrite
    );
#else
    const auto resolved = validate_portable_path(
        impl_->workspace_root,
        components,
        true
    );
    write_file_portable(resolved, content, overwrite);
#endif
}

std::vector<std::byte> NativeEnvironment::read_binary(std::string_view path) {
    const auto components = validate_relative_path(path);
#if defined(__linux__)
    return read_file_linux(impl_->root_descriptor.get(), components);
#elif defined(_WIN32)
    WindowsHandle file = open_windows_file(
        impl_->root_handle.get(),
        components,
        FILE_READ_DATA,
        FILE_OPEN
    );
    return read_file_windows(file.get());
#else
    const auto resolved = validate_portable_path(
        impl_->workspace_root,
        components,
        false
    );
    return read_file_portable(resolved);
#endif
}

ProcessResult NativeEnvironment::run_process(const ProcessRequest& request) {
#if defined(__linux__)
    return run_process_linux(
        request,
        impl_->workspace_root,
        impl_->executable_allowlist,
        impl_->environment_variable_allowlist
    );
#elif defined(_WIN32)
    return run_process_windows(
        request,
        impl_->workspace_root,
        impl_->executable_allowlist,
        impl_->environment_variable_allowlist
    );
#else
    (void)request;
    throw_error(
        EnvironmentErrorKind::ResourceUnavailable,
        "Process execution is unavailable on this platform"
    );
#endif
}

} // namespace ogk::env
