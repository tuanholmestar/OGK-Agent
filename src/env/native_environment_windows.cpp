#include <ogk/env/native_environment.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace ogk::env {
namespace {

constexpr std::size_t kMaxOutputBytes = 1024U * 1024U;
constexpr auto kDefaultTimeout = std::chrono::seconds(10);
constexpr auto kMaxTimeout = std::chrono::seconds(60);

std::wstring to_wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string from_wide(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring quote_arg(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    bool need = false;
    for (wchar_t c : arg) {
        if (c == L' ' || c == L'\t' || c == L'"' || c == L'\\') { need = true; break; }
    }
    if (!need) return arg;
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') { ++backslashes; }
        else if (c == L'"') { out.append(backslashes * 2 + 1, L'\\'); out += c; backslashes = 0; }
        else { out.append(backslashes, L'\\'); out += c; backslashes = 0; }
    }
    out.append(backslashes * 2, L'\\');
    out += L"\"";
    return out;
}

void close_handle(HANDLE& h) { if (h && h != INVALID_HANDLE_VALUE) { CloseHandle(h); h = nullptr; } }

} // namespace

ProcessResult NativeEnvironment::run_process_windows(
    const ProcessRequest& request,
    const std::filesystem::path& workspace_root,
    const std::vector<std::filesystem::path>& executable_allowlist,
    const std::vector<std::string>& environment_variable_allowlist
) const {
    (void)environment_variable_allowlist;
    ProcessResult result{};
    // validate executable in allowlist
    std::filesystem::path exe = request.executable;
    bool allowed = false;
    for (auto& a : executable_allowlist) {
        if (std::filesystem::equivalent(a, exe)) { allowed = true; break; }
    }
    if (!allowed) {
        throw EnvironmentError(EnvironmentErrorKind::PermissionDenied, "Executable not allowed");
    }

    // build command line
    std::wstring cmd = quote_arg(exe.wstring());
    for (auto& a : request.arguments) {
        cmd += L" ";
        cmd += quote_arg(to_wide(a));
    }

    // pipes
    SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
    HANDLE hStdoutR = nullptr, hStdoutW = nullptr;
    HANDLE hStderrR = nullptr, hStderrW = nullptr;
    CreatePipe(&hStdoutR, &hStdoutW, &sa, 0);
    CreatePipe(&hStderrR, &hStderrW, &sa, 0);
    SetHandleInformation(hStdoutR, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(hStderrR, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hStdoutW;
    si.hStdError = hStderrW;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');
    std::wstring cwd = workspace_root.wstring();
    BOOL ok = CreateProcessW(
        exe.wstring().c_str(),
        cmdBuf.data(),
        nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
        nullptr, cwd.c_str(), &si, &pi);
    if (!ok) {
        close_handle(hStdoutR); close_handle(hStdoutW);
        close_handle(hStderrR); close_handle(hStderrW);
        throw EnvironmentError(EnvironmentErrorKind::ExecutionFailed, "CreateProcess failed");
    }

    // job object for tree cleanup
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
    jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    AssignProcessToJobObject(job, pi.hProcess);

    ResumeThread(pi.hThread);

    close_handle(hStdoutW);
    close_handle(hStderrW);

    auto timeout = request.timeout;
    if (timeout > kMaxTimeout) timeout = kMaxTimeout;
    if (timeout.count() <= 0) timeout = kDefaultTimeout;

    std::string stdoutBuf, stderrBuf;
    std::array<char, 4096> buf{};
    DWORD start = GetTickCount();
    bool timedOut = false;
    while (true) {
        DWORD waited = WaitForSingleObject(pi.hProcess, 50);
        // read available
        for (int i = 0; i < 2; ++i) {
            HANDLE h = (i == 0) ? hStdoutR : hStderrR;
            std::string& target = (i == 0) ? stdoutBuf : stderrBuf;
            DWORD avail = 0;
            if (PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                DWORD toRead = (DWORD)std::min<std::size_t>(buf.size(), avail);
                if (target.size() + toRead > kMaxOutputBytes) toRead = (DWORD)(kMaxOutputBytes - target.size());
                DWORD read = 0;
                if (toRead > 0 && ReadFile(h, buf.data(), toRead, &read, nullptr)) {
                    target.append(buf.data(), read);
                }
            }
        }
        if (waited == WAIT_OBJECT_0) break;
        auto elapsed = GetTickCount() - start;
        if (elapsed >= (DWORD)std::chrono::duration_cast<std::chrono::milliseconds>(timeout).count()) {
            timedOut = true;
            TerminateProcess(pi.hProcess, 1);
            break;
        }
    }

    DWORD exitCode = 0;
    GetExitCodeProcess(pi.hProcess, &exitCode);

    close_handle(hStdoutR);
    close_handle(hStderrR);
    close_handle(pi.hThread);
    close_handle(pi.hProcess);
    close_handle(job);

    result.exit_code = (int)exitCode;
    result.stdout_bytes.assign(
        reinterpret_cast<const std::byte*>(stdoutBuf.data()),
        reinterpret_cast<const std::byte*>(stdoutBuf.data()) + stdoutBuf.size());
    result.stderr_bytes.assign(
        reinterpret_cast<const std::byte*>(stderrBuf.data()),
        reinterpret_cast<const std::byte*>(stderrBuf.data()) + stderrBuf.size());
    result.stop_reason = timedOut ? ProcessStopReason::TimedOut : ProcessStopReason::Exited;
    return result;
}

} // namespace ogk::env
