#include <ogk/env/native_environment.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <optional>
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

struct HandleGuard {
    HANDLE h = nullptr;
    ~HandleGuard() { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};

std::wstring to_wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) throw EnvironmentError(EnvironmentErrorKind::InvalidArgument, "Invalid UTF-8");
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), w.data(), n);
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

std::vector<std::byte> to_bytes(const std::string& s) {
    return {reinterpret_cast<const std::byte*>(s.data()),
            reinterpret_cast<const std::byte*>(s.data()) + s.size()};
}

} // namespace

ProcessResult NativeEnvironment::run_process_windows(
    const ProcessRequest& request,
    const std::filesystem::path& workspace_root,
    const std::vector<std::filesystem::path>& executable_allowlist,
    const std::vector<std::string>& environment_variable_allowlist
) const {
    ProcessResult result{};

    if (request.executable.empty() ||
        request.executable.find('\0') != std::string::npos) {
        throw EnvironmentError(EnvironmentErrorKind::InvalidArgument,
            "Executable must be a non-empty path without NUL bytes");
    }
    const std::filesystem::path requested_executable(request.executable);
    if (!requested_executable.is_absolute()) {
        throw EnvironmentError(EnvironmentErrorKind::InvalidArgument,
            "Executable path must be absolute");
    }
    for (const auto& argument : request.arguments) {
        if (argument.find('\0') != std::string::npos) {
            throw EnvironmentError(EnvironmentErrorKind::InvalidArgument,
                "Process arguments cannot contain NUL bytes");
        }
    }

    // allowlist check
    bool allowed = false;
    for (auto& a : executable_allowlist) {
        std::error_code ec;
        if (std::filesystem::equivalent(a, request.executable, ec) && !ec) { allowed = true; break; }
    }
    if (!allowed) {
        throw EnvironmentError(EnvironmentErrorKind::PermissionDenied, "Executable not allowed");
    }
    if (!std::filesystem::exists(request.executable)) {
        throw EnvironmentError(EnvironmentErrorKind::NotFound, "Executable not found");
    }

    // Timeout and output-limit validation must happen before any process
    // creation so an invalid request never starts the helper.
    std::chrono::milliseconds timeout = request.timeout;
    if (timeout.count() == 0) {
        timeout = kDefaultTimeout;
    }
    if (timeout.count() < 0 || timeout > kMaxTimeout) {
        throw EnvironmentError(EnvironmentErrorKind::InvalidArgument,
            "Process timeout must be greater than zero and at most 60 seconds");
    }
    if (request.stdout_limit_bytes > kMaxOutputBytes ||
        request.stderr_limit_bytes > kMaxOutputBytes) {
        throw EnvironmentError(EnvironmentErrorKind::InvalidArgument,
            "Process output limits cannot exceed 1 MiB per stream");
    }
    auto timeoutMs = timeout;
    std::size_t stdoutLimit = request.stdout_limit_bytes;
    std::size_t stderrLimit = request.stderr_limit_bytes;

    std::wstring exeWide = to_wide(request.executable);
    // build command line
    std::wstring cmd = quote_arg(exeWide);
    for (auto& a : request.arguments) {
        SetLastError(ERROR_SUCCESS);
        to_wide(a); // validate UTF-8
        cmd += L" ";
        cmd += quote_arg(to_wide(a));
    }

    // build env block (allowlisted variables only; no parent inheritance)
    // Format: NAME1=VAL1\0NAME2=VAL2\0\0
    std::wstring envBlock;
    for (auto& name : environment_variable_allowlist) {
        if (name.empty()) continue;
        if (name.find('=') != std::string::npos) continue;
        std::wstring wname = to_wide(name);
        SetLastError(ERROR_SUCCESS);
        DWORD needed = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
        if (needed == 0) {
            DWORD err = GetLastError();
            if (err != ERROR_ENVVAR_NOT_FOUND) {
                // Unexpected error querying the variable; skip it.
            }
            continue; // variable not set
        }
        std::wstring wval(needed, L'\0');
        SetLastError(ERROR_SUCCESS);
        DWORD got = GetEnvironmentVariableW(wname.c_str(), wval.data(), needed);
        if (got == 0 && GetLastError() != ERROR_SUCCESS) continue;
        wval.resize(got);
        envBlock += wname;
        envBlock.push_back(L'=');
        envBlock += wval;
        envBlock.push_back(L'\0');
    }
    // Block terminator: one additional NUL after the last entry.
    // Empty allowlist must produce \0\0 (valid empty environment block).
    const bool block_was_empty = envBlock.empty();
    envBlock.push_back(L'\0');
    if (block_was_empty) envBlock.push_back(L'\0');

    // pipes
    SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
    HandleGuard hStdoutR, hStdoutW, hStderrR, hStderrW, hStdinR, hStdinW;
    if (!CreatePipe(&hStdoutR.h, &hStdoutW.h, &sa, 0)) throw EnvironmentError(EnvironmentErrorKind::ExecutionFailed, "pipe");
    if (!CreatePipe(&hStderrR.h, &hStderrW.h, &sa, 0)) throw EnvironmentError(EnvironmentErrorKind::ExecutionFailed, "pipe");
    if (!CreatePipe(&hStdinR.h, &hStdinW.h, &sa, 0)) throw EnvironmentError(EnvironmentErrorKind::ExecutionFailed, "pipe");
    SetHandleInformation(hStdoutR.h, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(hStderrR.h, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(hStdinR.h, HANDLE_FLAG_INHERIT, 0);

    // STARTUPINFOEX with handle list
    SIZE_T attrSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<std::byte> attrBuf(attrSize);
    auto* attrList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
    if (!InitializeProcThreadAttributeList(attrList, 1, 0, &attrSize)) {
        throw EnvironmentError(EnvironmentErrorKind::ExecutionFailed, "attr init");
    }
    HANDLE handles[] = { hStdinW.h, hStdoutW.h, hStderrW.h };
    if (!UpdateProcThreadAttribute(attrList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr, nullptr)) {
        DeleteProcThreadAttributeList(attrList);
        throw EnvironmentError(EnvironmentErrorKind::ExecutionFailed, "attr update");
    }

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdOutput = hStdoutW.h;
    si.StartupInfo.hStdError = hStderrW.h;
    si.StartupInfo.hStdInput = hStdinW.h;
    si.lpAttributeList = attrList;

    // job object
    HandleGuard job;
    job.h = CreateJobObjectW(nullptr, nullptr);
    if (!job.h) {
        DeleteProcThreadAttributeList(attrList);
        throw EnvironmentError(EnvironmentErrorKind::ExecutionFailed, "job create");
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
    jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job.h, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli))) {
        DeleteProcThreadAttributeList(attrList);
        throw EnvironmentError(EnvironmentErrorKind::ExecutionFailed, "job info");
    }

    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');
    std::wstring cwd = workspace_root.wstring();

    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(
        exeWide.c_str(),
        cmdBuf.data(),
        nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
        envBlock.data(),
        cwd.c_str(), &si.StartupInfo, &pi);
    if (!ok) {
        DWORD create_err = GetLastError();
        DeleteProcThreadAttributeList(attrList);
        fprintf(stderr, "[OGK-DIAG] CreateProcessW failed, err=%lu, exe=%s\n",
                create_err, from_wide(exeWide).c_str());
        throw EnvironmentError(EnvironmentErrorKind::ExecutionFailed, "CreateProcess failed");
    }
    fprintf(stderr, "[OGK-DIAG] CreateProcessW ok, cmd=%s\n", from_wide(cmd).c_str());
    HandleGuard hThread, hProcess;
    hThread.h = pi.hThread;
    hProcess.h = pi.hProcess;

    if (!AssignProcessToJobObject(job.h, hProcess.h)) {
        DWORD err = GetLastError();
        TerminateProcess(hProcess.h, 1);
        WaitForSingleObject(hProcess.h, 5000);
        DeleteProcThreadAttributeList(attrList);
        (void)err;
        throw EnvironmentError(EnvironmentErrorKind::ExecutionFailed, "job assign");
    }
    fprintf(stderr, "[OGK-DIAG] AssignProcessToJobObject ok\n");

    DeleteProcThreadAttributeList(attrList);

    // close write ends in parent (closes the handles, then detaches guard)
    if (hStdinW.h) { CloseHandle(hStdinW.h); hStdinW.h = nullptr; }
    if (hStdoutW.h) { CloseHandle(hStdoutW.h); hStdoutW.h = nullptr; }
    if (hStderrW.h) { CloseHandle(hStderrW.h); hStderrW.h = nullptr; }

    if (ResumeThread(hThread.h) == static_cast<DWORD>(-1)) {
        TerminateProcess(hProcess.h, 1);
        WaitForSingleObject(hProcess.h, 5000);
        throw EnvironmentError(EnvironmentErrorKind::ExecutionFailed, "resume failed");
    }
    fprintf(stderr, "[OGK-DIAG] ResumeThread ok\n");

    std::string stdoutBuf, stderrBuf;
    bool outputLimitHit = false;
    bool timedOut = false;

    auto readPipe = [&](HANDLE h, std::string& target, std::size_t limit) {
        char buf[4096];
        DWORD avail = 0;
        if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) {
            // Pipe may be closing; treat as no data available.
            return;
        }
        if (avail == 0) return;
        DWORD toRead = (DWORD)std::min<std::size_t>(sizeof(buf), avail);
        if (target.size() >= limit) { toRead = 0; }
        else if (target.size() + toRead > limit) toRead = (DWORD)(limit - target.size());
        if (toRead == 0) {
            // Limit reached; check if more data remains.
            DWORD avail2 = 0;
            if (PeekNamedPipe(h, nullptr, 0, nullptr, &avail2, nullptr) && avail2 > 0) {
                outputLimitHit = true;
            }
            return;
        }
        DWORD read = 0;
        if (!ReadFile(h, buf, toRead, &read, nullptr) || read == 0) {
            // Read error or EOF; stop reading from this pipe.
            return;
        }
        target.append(buf, read);
        // Check if more data remains beyond the limit.
        if (target.size() >= limit) {
            DWORD avail2 = 0;
            if (PeekNamedPipe(h, nullptr, 0, nullptr, &avail2, nullptr) && avail2 > 0) {
                outputLimitHit = true;
            }
        }
    };

    DWORD start = GetTickCount();
    while (true) {
        DWORD waited = WaitForSingleObject(hProcess.h, 25);
        if (waited == WAIT_FAILED) {
            // Wait call itself failed (e.g. invalid handle); cannot safely
            // continue. Report an internal error after cleanup.
            DWORD wait_err = GetLastError();
            TerminateJobObject(job.h, 1);
            TerminateProcess(hProcess.h, 1);
            (void)wait_err;
            throw EnvironmentError(EnvironmentErrorKind::ExecutionFailed, "WaitForSingleObject failed");
        }
        readPipe(hStdoutR.h, stdoutBuf, stdoutLimit);
        readPipe(hStderrR.h, stderrBuf, stderrLimit);

        if (stdoutBuf.size() >= stdoutLimit || stderrBuf.size() >= stderrLimit) {
            // check if actually exceeded
            DWORD a1=0,a2=0;
            PeekNamedPipe(hStdoutR.h,nullptr,0,nullptr,&a1,nullptr);
            PeekNamedPipe(hStderrR.h,nullptr,0,nullptr,&a2,nullptr);
            if ((stdoutBuf.size() >= stdoutLimit && a1 > 0) || (stderrBuf.size() >= stderrLimit && a2 > 0)) {
                outputLimitHit = true;
            }
        }

        if (waited == WAIT_OBJECT_0) break;
        if (outputLimitHit) break;
        auto elapsed = GetTickCount() - start;
        if (elapsed >= (DWORD)timeoutMs.count()) { timedOut = true; break; }
    }

    // Ensure the whole process tree is gone so no descendant can keep pipe
    // write handles open and block the drain below.
    // Only terminate the job when we forced the process to stop; a naturally
    // exited process needs no termination. The HandleGuard destructor closes
    // the job handle (KILL_ON_JOB_CLOSE kills any remaining descendants).
    if (timedOut || outputLimitHit) {
        if (!TerminateJobObject(job.h, 1)) {
            // Job object termination failed; attempt direct process termination.
            TerminateProcess(hProcess.h, 1);
        }
        DWORD termWait = WaitForSingleObject(hProcess.h, 5000);
        if (termWait == WAIT_FAILED || termWait == WAIT_TIMEOUT) {
            // Process did not terminate within the bounded wait. Continue
            // cleanup anyway to avoid hanging indefinitely.
        }
    }

    // drain remaining - non-blocking via PeekNamedPipe to avoid deadlock
    // when a descendant still holds a pipe write handle.
    for (int i = 0; i < 2; ++i) {
        HANDLE h = (i == 0) ? hStdoutR.h : hStderrR.h;
        std::string& target = (i == 0) ? stdoutBuf : stderrBuf;
        std::size_t limit = (i == 0) ? stdoutLimit : stderrLimit;
        char buf[4096];
        DWORD read = 0;
        while (target.size() < limit) {
            DWORD avail = 0;
            if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) break;
            if (avail == 0) break;
            DWORD toRead = (DWORD)std::min<std::size_t>(sizeof(buf), avail);
            std::size_t space = limit - target.size();
            if (toRead > space) toRead = (DWORD)space;
            if (toRead == 0) { outputLimitHit = true; break; }
            if (!ReadFile(h, buf, toRead, &read, nullptr) || read == 0) break;
            target.append(buf, read);
            if (static_cast<std::size_t>(read) < toRead) { outputLimitHit = true; break; }
        }
    }

    if (timedOut) {
        result.stop_reason = ProcessStopReason::TimedOut;
        result.truncated = outputLimitHit;
        result.stdout_bytes = to_bytes(stdoutBuf);
        result.stderr_bytes = to_bytes(stderrBuf);
        fprintf(stderr, "[OGK-DIAG] TimedOut, stdout=%zu, stderr=%zu\n",
                stdoutBuf.size(), stderrBuf.size());
        return result;
    }
    if (outputLimitHit) {
        result.stop_reason = ProcessStopReason::OutputLimit;
        result.truncated = true;
        result.stdout_bytes = to_bytes(stdoutBuf);
        result.stderr_bytes = to_bytes(stderrBuf);
        fprintf(stderr, "[OGK-DIAG] OutputLimit, stdout=%zu, stderr=%zu\n",
                stdoutBuf.size(), stderrBuf.size());
        return result;
    }

    result.stop_reason = ProcessStopReason::Exited;
    result.truncated = false;
    DWORD exitCode = 0;
    if (!GetExitCodeProcess(hProcess.h, &exitCode)) {
        DWORD err = GetLastError();
        fprintf(stderr, "[OGK-DIAG] GetExitCodeProcess failed, err=%lu\n", err);
        throw EnvironmentError(EnvironmentErrorKind::ExecutionFailed, "GetExitCodeProcess failed");
    }
    fprintf(stderr, "[OGK-DIAG] GetExitCodeProcess ok, code=%lu\n", exitCode);
    if (exitCode == STILL_ACTIVE) {
        throw EnvironmentError(EnvironmentErrorKind::ExecutionFailed, "process still active");
    }
    result.exit_code = (int)exitCode;
    result.stdout_bytes = to_bytes(stdoutBuf);
    result.stderr_bytes = to_bytes(stderrBuf);
    fprintf(stderr, "[OGK-DIAG] Exited, code=%d, stdout=%zu, stderr=%zu\n",
            (int)exitCode, stdoutBuf.size(), stderrBuf.size());
    return result;
}

} // namespace ogk::env

